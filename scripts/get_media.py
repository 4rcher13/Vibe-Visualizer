import sys
import asyncio
import os
import mmap
import ctypes
import struct
from typing import NamedTuple, Optional

# Import Windows Runtime APIs
try:
    from winrt.windows.media.control import (
        GlobalSystemMediaTransportControlsSessionManager as SessionManager,
        GlobalSystemMediaTransportControlsSession as Session,
        GlobalSystemMediaTransportControlsSessionPlaybackStatus as PlaybackStatus,
    )
    from winrt.windows.storage.streams import DataReader
except ImportError:
    sys.exit(1)

# Intentar importar Pillow para generación de arte en Python si está disponible
try:
    from PIL import Image
    import io
    HAS_PIL = True
except ImportError:
    HAS_PIL = False

SHM_NAME = "VibeVisualizerMetadata"
SHM_SIZE = 65536
PARENT_CHECK_INTERVAL = 3.0

VIBE_MAGIC = 0x56494245
VIBE_VERSION = 4
ART_SOURCE_WIDTH = 80
ART_SOURCE_HEIGHT = 80

STATUS_IDLE = 0
STATUS_PLAYING = 1
STATUS_PAUSED = 2


class MediaProperties(NamedTuple):
    title: str
    artist: str
    album: str
    status: int


EMPTY_MEDIA = MediaProperties("", "", "", STATUS_IDLE)


def check_parent_alive(parent_pid: int) -> bool:
    """Comprueba si el proceso C padre sigue activo en Windows."""
    try:
        PROCESS_QUERY_LIMITED_INFORMATION = 0x1000
        kernel32 = ctypes.windll.kernel32

        handle = kernel32.OpenProcess(
            PROCESS_QUERY_LIMITED_INFORMATION,
            False,
            parent_pid,
        )

        if not handle:
            return False

        try:
            exit_code = ctypes.c_ulong()
            if not kernel32.GetExitCodeProcess(handle, ctypes.byref(exit_code)):
                return False

            return exit_code.value == 259  # STILL_ACTIVE
        finally:
            kernel32.CloseHandle(handle)

    except Exception:
        return True


async def extract_art_pixels_py(session: Session) -> Optional[bytes]:
    """Extrae RGB 80x80; el ejecutable principal adapta el arte a la terminal."""
    if not HAS_PIL:
        return None
    try:
        props = await session.try_get_media_properties_async()
        if not props or not props.thumbnail:
            return None

        stream = await props.thumbnail.open_read_async()
        if not stream or stream.size == 0:
            return None

        reader = DataReader(stream.get_input_stream_at(0))
        await reader.load_async(stream.size)
        raw_bytes = reader.read_bytes(stream.size)

        img = Image.open(io.BytesIO(bytes(raw_bytes))).convert("RGB")
        img = img.resize((ART_SOURCE_WIDTH, ART_SOURCE_HEIGHT), Image.Resampling.BILINEAR)
        return img.tobytes()
    except Exception:
        return None


def _encode_cstr(text: str, size: int = 128) -> bytes:
    raw = text.encode("utf-8")[: size - 1]
    return raw + b"\0" * (size - len(raw))


def write_metadata_v4(
    shm: mmap.mmap,
    seq: int,
    title: str,
    artist: str,
    album: str,
    status: int,
    art_pixels: Optional[bytes],
) -> None:
    """Escribe la estructura binaria SharedPayload v4 en memoria compartida."""
    pixel_len = ART_SOURCE_WIDTH * ART_SOURCE_HEIGHT * 3
    has_art = 1 if art_pixels and len(art_pixels) == pixel_len else 0

    title_bytes = _encode_cstr(title, 128)
    artist_bytes = _encode_cstr(artist, 128)
    album_bytes = _encode_cstr(album, 128)
    pixels_bytes = art_pixels if has_art else b"\0" * pixel_len

    # struct: magic(I), version(I), seq(I), title(128s), artist(128s), has_art(i), RGB(80*80*3), album(128s), status(i)
    payload = struct.pack(
        f"<III128s128si{pixel_len}s128si",
        VIBE_MAGIC,
        VIBE_VERSION,
        seq,
        title_bytes,
        artist_bytes,
        has_art,
        pixels_bytes,
        album_bytes,
        status,
    )

    shm.seek(0)
    shm.write(payload)
    remaining = SHM_SIZE - len(payload)
    if remaining > 0:
        shm.write(b"\0" * remaining)


class MediaWatcher:
    def __init__(self, shm: mmap.mmap):
        self.shm = shm
        self.manager: Optional[SessionManager] = None
        self.current_session: Optional[Session] = None
        self._media_token = None
        self._playback_token = None
        self._loop = asyncio.get_event_loop()
        self.last_media: Optional[MediaProperties] = None
        self.last_track_key: Optional[tuple[str, str, str]] = None
        self.cached_art: Optional[bytes] = None
        self.seq = 0

    async def start(self):
        self.manager = await SessionManager.request_async()
        self.manager.add_current_session_changed(self._on_current_session_changed)
        await self._attach_to_current_session()

    def _on_current_session_changed(self, *args):
        self._loop.call_soon_threadsafe(
            lambda: asyncio.ensure_future(self._attach_to_current_session())
        )

    def _on_media_properties_changed(self, sender, args):
        self._loop.call_soon_threadsafe(
            lambda: asyncio.ensure_future(self._refresh_media())
        )

    def _on_playback_info_changed(self, sender, args):
        self._loop.call_soon_threadsafe(
            lambda: asyncio.ensure_future(self._refresh_media())
        )

    async def _attach_to_current_session(self):
        if self.current_session is not None:
            if self._media_token is not None:
                try:
                    self.current_session.remove_media_properties_changed(self._media_token)
                except Exception:
                    pass
                self._media_token = None
            if self._playback_token is not None:
                try:
                    self.current_session.remove_playback_info_changed(self._playback_token)
                except Exception:
                    pass
                self._playback_token = None

        self.current_session = self.manager.get_current_session()

        if self.current_session is not None:
            self._media_token = self.current_session.add_media_properties_changed(self._on_media_properties_changed)
            self._playback_token = self.current_session.add_playback_info_changed(self._on_playback_info_changed)

        await self._refresh_media()

    async def _refresh_media(self):
        media = await self._get_media_info()
        if media != self.last_media:
            self.last_media = media
            self.seq += 1
            track_key = (media.title, media.artist, media.album)
            if track_key != self.last_track_key:
                self.last_track_key = track_key
                self.cached_art = None
                if self.current_session and (media.title or media.artist or media.album):
                    self.cached_art = await extract_art_pixels_py(self.current_session)
            write_metadata_v4(
                self.shm,
                self.seq,
                media.title,
                media.artist,
                media.album,
                media.status,
                self.cached_art,
            )

    async def _get_media_info(self) -> MediaProperties:
        try:
            if self.current_session is None:
                return EMPTY_MEDIA

            status = STATUS_IDLE
            try:
                pb_info = self.current_session.get_playback_info()
                if pb_info is not None:
                    if pb_info.playback_status == PlaybackStatus.PLAYING:
                        status = STATUS_PLAYING
                    elif pb_info.playback_status == PlaybackStatus.PAUSED:
                        status = STATUS_PAUSED
            except Exception:
                pass

            info = await self.current_session.try_get_media_properties_async()
            if info is None:
                return EMPTY_MEDIA

            title = info.title.strip() if info.title else ""
            artist = info.artist.strip() if info.artist else ""
            album = info.album_title.strip() if info.album_title else ""

            return MediaProperties(title, artist, album, status)

        except Exception:
            return EMPTY_MEDIA


async def main():
    parent_pid = os.getppid()
    shm = None

    try:
        shm = mmap.mmap(
            -1,
            SHM_SIZE,
            tagname=SHM_NAME,
            access=mmap.ACCESS_WRITE,
        )
    except Exception:
        return

    try:
        watcher = MediaWatcher(shm)
        await watcher.start()

        while check_parent_alive(parent_pid):
            await asyncio.sleep(PARENT_CHECK_INTERVAL)

    except KeyboardInterrupt:
        pass
    finally:
        if shm is not None:
            shm.close()


if __name__ == "__main__":
    asyncio.run(main())
