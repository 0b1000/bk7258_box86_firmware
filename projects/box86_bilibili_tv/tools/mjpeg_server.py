#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Transcode videos to a BOX86 JPEG stream over HTTP."""
import argparse
from collections import deque
from contextlib import ExitStack
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import hmac
import io
import ipaddress
import json
import os
import re
import secrets
from itertools import chain
from pathlib import Path
import shutil
import socket
import struct
import subprocess
from socketserver import BaseRequestHandler, UDPServer
from threading import Lock, Thread
from urllib.parse import parse_qs, urlencode, urlsplit
from urllib.request import HTTPRedirectHandler, ProxyHandler, Request, build_opener

from PIL import Image


WIDTH, HEIGHT, FPS = 480, 272, 15
FRAME_BYTES = WIDTH * HEIGHT * 3
AUDIO_RATE = 48000
PCM_BYTES = AUDIO_RATE // FPS * 2
MAX_JPEG = 256 * 1024
STREAM_PATH = "/mjpeg"
CARD_PATH = "/bilibili"
DISCOVERY_PORT = 8766
DISCOVERY_REQUEST = b"BOX86_DISCOVER/1"
CDN_DOMAINS = ("bilivideo.com", "bilivideo.cn")
PLAYURL_API = "https://api.bilibili.com/x/player/playurl"
USER_AGENT = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 Chrome/124.0 Safari/537.36"
FILTER = (
    f"fps={FPS},scale={WIDTH}:{HEIGHT}:force_original_aspect_ratio=decrease:"
    f"force_divisible_by=2,pad={WIDTH}:{HEIGHT}:(ow-iw)/2:(oh-ih)/2,setsar=1"
)


def is_cdn_url(source):
    if not isinstance(source, str) or any(not 32 < ord(char) < 127 for char in source):
        return False
    try:
        url = urlsplit(source)
        return (url.scheme == "https" and url.username is None and url.port in (None, 443)
                and url.hostname is not None
                and any(url.hostname.endswith("." + domain) for domain in CDN_DOMAINS))
    except ValueError:
        return False


class NoRedirect(HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        return None


def backup_sources(bvid, cid, original):
    if not bvid:
        return
    params = urlencode(dict(bvid=bvid, cid=cid, qn=16, fnval=0, fnver=0,
                            fourk=0, platform="pc", high_quality=1))
    req = Request(PLAYURL_API + "?" + params, headers={
        "User-Agent": USER_AGENT, "Referer": "https://www.bilibili.com/",
    })
    try:
        with build_opener(ProxyHandler({}), NoRedirect()).open(req, timeout=3) as response:
            payload = json.loads(response.read(65536))
        media = payload["data"]["durl"][0]
        candidates = [*(media.get("backup_url") or [])[:2], media.get("url")]
    except (OSError, ValueError, KeyError, IndexError, TypeError, AttributeError):
        return
    seen = {original}
    for source in candidates:
        if is_cdn_url(source) and source not in seen:
            seen.add(source)
            yield source


def avi_header(pipe):
    if (header := pipe.read(12))[:4] != b"RIFF" or header[8:] != b"AVI ":
        raise ValueError("Expected FFmpeg AVI output")
    has_audio = False
    while len(chunk := pipe.read(8)) == 8:
        tag, size = struct.unpack("<4sI", chunk)
        if tag == b"LIST":
            kind = pipe.read(4)
            if kind == b"movi":
                return has_audio
            size -= 4
        if not 0 <= size <= 65536:
            raise ValueError("Invalid AVI header")
        body = pipe.read(size + (size & 1))
        has_audio |= tag == b"LIST" and kind == b"hdrl" and (
            b"strh" + struct.pack("<I", 56) + b"auds" in body
        )
    raise ValueError("AVI video data missing")


def media_frames(pipe, has_audio):
    video, pcm = deque(), bytearray()
    while chunk := pipe.read(8):
        if len(chunk) != 8:
            raise ValueError("Truncated AVI chunk")
        tag, size = struct.unpack("<4sI", chunk)
        if size > FRAME_BYTES:
            raise ValueError("Invalid AVI chunk")
        payload = pipe.read(size + (size & 1))
        if len(payload) < size:
            raise ValueError("Truncated AVI packet")
        if tag in (b"00dc", b"00db") and size == FRAME_BYTES:
            video.append(payload)
        elif tag == b"01wb" and has_audio:
            pcm.extend(payload[:size])
        while video and (not has_audio or len(pcm) >= PCM_BYTES):
            yield video.popleft(), bytes(pcm[:PCM_BYTES])
            del pcm[:PCM_BYTES]
        if len(video) > 8:
            # Fill unusually long gaps in the audio track with silence.
            yield video.popleft(), b"\0" * PCM_BYTES
        if not video and len(pcm) > PCM_BYTES * 16:
            del pcm[PCM_BYTES * 16:]
    while video:
        yield video.popleft(), bytes(pcm[:PCM_BYTES]).ljust(PCM_BYTES, b"\0") if has_audio else b""
        del pcm[:PCM_BYTES]


def probe_duration(ffmpeg, source):
    ffprobe = Path(ffmpeg).with_name("ffprobe" + Path(ffmpeg).suffix)
    try:
        raw = subprocess.check_output(
            [str(ffprobe), "-v", "error", "-show_entries", "format=duration",
             "-of", "default=noprint_wrappers=1:nokey=1", source],
            timeout=8, stderr=subprocess.DEVNULL,
        )
        return max(0, min(int(float(raw) * 1000), 0x7fffffff))
    except (OSError, ValueError, OverflowError, subprocess.SubprocessError):
        return 0


def load_token(manual, path):
    if manual is not None:
        token = manual
    else:
        try:
            fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
        except FileExistsError:
            token = path.read_text(encoding="ascii").strip()
        else:
            token = secrets.token_hex(12)
            with os.fdopen(fd, "w", encoding="ascii") as output:
                output.write(token + "\n")
    if not re.fullmatch(r"[A-Za-z0-9_.-]{1,64}", token):
        raise ValueError("Access password must contain 1–64 ASCII letters, digits, dots, underscores or hyphens")
    return token


class StreamHandler(BaseHTTPRequestHandler):
    timeout = 8

    def authorized(self):
        header = self.headers.get("Authorization", "").encode("latin-1")
        if hmac.compare_digest(header, self.server.authorization):
            return True
        self.send_response(401)
        self.send_header("WWW-Authenticate", 'Bearer realm="BOX86"')
        self.end_headers()
        return False

    def do_GET(self):
        path = urlsplit(self.path).path
        if path == CARD_PATH:
            if self.authorized():
                self.send_response(204)
                self.end_headers()
            return
        if path != STREAM_PATH or self.server.source is None:
            self.send_error(404)
            return
        if self.authorized():
            self.stream(self.server.source)

    def do_POST(self):
        if urlsplit(self.path).path != CARD_PATH:
            self.send_error(404)
            return
        if not self.authorized():
            return
        try:
            length = int(self.headers["Content-Length"])
            if not 0 < length <= 2048:
                raise ValueError
            request = self.rfile.read(length)
            if len(request) != length:
                raise ValueError
            source = request.decode("ascii")
            if not is_cdn_url(source):
                raise ValueError
        except (ValueError, TypeError):
            self.send_error(400, "Expected a Bilibili media URL")
            return
        except (ConnectionError, TimeoutError):
            return
        self.stream(source, from_card=True)

    def stream(self, source, *, from_card=False):
        params = parse_qs(urlsplit(self.path).query)
        try:
            start = int(params.get("start", ["0"])[0])
            duration = int(params.get("duration", ["0"])[0]) if from_card else self.server.duration
            bvid = params.get("bvid", [""])[0] if from_card else ""
            cid = params.get("cid", [""])[0] if from_card else ""
            if not 0 <= start <= 0x7fffffff or not 0 <= duration <= 0x7fffffff:
                raise ValueError
            if start and (not duration or start >= duration):
                raise ValueError
            if (bvid or cid) and (not re.fullmatch(r"BV[A-Za-z0-9]{10}", bvid) or
                                  not re.fullmatch(r"[1-9][0-9]{0,19}", cid)):
                raise ValueError
        except ValueError:
            self.send_error(400, "Invalid playback position")
            return
        if not self.server.stream_lock.acquire(blocking=False):
            self.send_error(503, "A stream is already playing")
            return
        try:
            for candidate in chain((source,), backup_sources(bvid, cid, source)):
                if candidate != source:
                    self.log_message("Trying CDN %s for %s", urlsplit(candidate).hostname, bvid)
                if self.serve_video(candidate, from_card, start, duration):
                    break
                if bvid:
                    self.log_message("CDN %s did not produce a frame for %s", urlsplit(candidate).hostname, bvid)
            else:
                self.send_error(502, "FFmpeg did not produce a video frame")
        except (ConnectionError, TimeoutError):
            pass
        finally:
            self.server.stream_lock.release()

    def serve_video(self, source, from_card, start, duration):
        command = [self.server.ffmpeg, "-nostdin", "-loglevel", "error", "-rw_timeout", "5000000"]
        if from_card:
            command.extend([
                "-protocol_whitelist", "https,tls,tcp",
                "-max_redirects", "0", "-f", "mov",
                "-referer", "https://www.bilibili.com/", "-user_agent", USER_AGENT,
            ])
        if start:
            command.extend(["-ss", f"{start / 1000:.3f}"])
        command.extend([
            "-i", source, "-map", "0:v:0", "-map", "0:a:0?", "-sn", "-dn",
            "-vf", FILTER, "-pix_fmt", "bgr24", "-c:v", "rawvideo", "-threads:v", "1",
            "-c:a", "pcm_s16le", "-ar", str(AUDIO_RATE), "-ac", "1",
            "-af", f"aresample={AUDIO_RATE}:async=1:first_pts=0,asetnsamples=n={AUDIO_RATE // FPS}:p=1",
            "-max_interleave_delta", "400000", "-f", "avi", "pipe:1",
        ])
        try:
            decoder = subprocess.Popen(command, stdout=subprocess.PIPE)
        except OSError:
            self.send_error(500, "Could not start FFmpeg")
            return True

        with decoder:
            try:
                try:
                    has_audio = avi_header(decoder.stdout)
                    frames = media_frames(decoder.stdout, has_audio)
                    first = next(frames)
                except (ValueError, StopIteration):
                    return False
                self.send_response(200)
                self.send_header("Content-Type", "application/x-box86-mjpeg")
                self.send_header("Cache-Control", "no-store")
                self.send_header("Connection", "close")
                self.end_headers()

                # A BJM2 record contains one JPEG and its 1/15 second PCM block.
                self.wfile.write(struct.pack(">4sII", b"BJM2", duration, AUDIO_RATE if has_audio else 0))
                for raw, pcm in chain((first,), frames):
                    image = Image.frombytes("RGB", (WIDTH, HEIGHT), raw, "raw", "BGR")
                    with io.BytesIO() as output:
                        image.save(output, "JPEG", quality=78, subsampling=1)
                        jpeg = output.getvalue()
                    if len(jpeg) > MAX_JPEG:
                        return True
                    self.wfile.write(struct.pack(">I", len(jpeg)) + jpeg + pcm)
                if decoder.wait() == 0:
                    self.wfile.write(struct.pack(">I", 0))
                return True
            finally:
                if decoder.poll() is None:
                    decoder.terminate()
                    try:
                        decoder.wait(timeout=2)
                    except subprocess.TimeoutExpired:
                        decoder.kill()


class DiscoveryHandler(BaseRequestHandler):
    def handle(self):
        packet, sock = self.request
        if packet == DISCOVERY_REQUEST:
            sock.sendto(f"BOX86/1 {self.server.stream_port}".encode("ascii"), self.client_address)


def list_local_ipv4():
    """Return deduplicated non-loopback IPv4 addresses, primary route first."""
    candidates = []
    try:
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
            sock.connect(("8.8.8.8", 80))
            candidates.append(sock.getsockname()[0])
    except OSError:
        pass
    try:
        for info in socket.getaddrinfo(socket.gethostname(), None, socket.AF_INET):
            candidates.append(info[4][0])
    except OSError:
        pass

    result = []
    seen = set()
    for addr in candidates:
        if addr in seen:
            continue
        try:
            ip = ipaddress.IPv4Address(addr)
        except ipaddress.AddressValueError:
            continue
        if ip.is_loopback or ip.is_link_local or ip.is_unspecified or ip.is_multicast:
            continue
        seen.add(addr)
        result.append(addr)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("video", nargs="?", help="optional input for the manual /mjpeg endpoint")
    parser.add_argument("--bind", default="0.0.0.0", help="HTTP listen address (default: all IPv4 interfaces)")
    parser.add_argument("--port", type=int, default=8765)
    parser.add_argument("--ffmpeg", default="ffmpeg")
    parser.add_argument("--token", default=os.environ.get("BOX86_TRANSCODER_TOKEN"),
                        help="manually provision the access password")
    parser.add_argument("--token-file", type=Path, default=Path(__file__).with_name(".box86-transcoder-token"),
                        help="where to save an automatically generated password")
    args = parser.parse_args()
    ffmpeg = shutil.which(args.ffmpeg)
    if not ffmpeg:
        parser.error("FFmpeg executable not found")
    source = args.video
    if source is not None and not source.startswith(("http://", "https://")):
        path = Path(source)
        if not path.is_file():
            parser.error("input file not found")
        source = str(path.resolve())

    try:
        token = load_token(args.token, args.token_file)
    except (OSError, ValueError) as error:
        parser.error(str(error))
    print(f"BOX86 access password: {token}", flush=True)
    if args.token is None:
        print(f"BOX86 access password file: {args.token_file}", flush=True)

    with ExitStack() as stack:
        server = stack.enter_context(ThreadingHTTPServer((args.bind, args.port), StreamHandler))
        server.stream_lock = Lock()
        server.ffmpeg = ffmpeg
        server.authorization = ("Bearer " + token).encode("ascii")
        server.source = source
        server.duration = probe_duration(ffmpeg, source) if source is not None else 0
        discovery = stack.enter_context(UDPServer(("", DISCOVERY_PORT), DiscoveryHandler))
        discovery.stream_port = server.server_port
        Thread(target=discovery.serve_forever, daemon=True).start()
        stack.callback(discovery.shutdown)
        host = server.server_address[0]
        if host == "0.0.0.0":
            ips = list_local_ipv4()
            if ips:
                print("BOX86 server URLs:", flush=True)
                for ip in ips:
                    print(f"  http://{ip}:{server.server_port}{CARD_PATH}", flush=True)
                primary_host = ips[0]
            else:
                primary_host = "LAN_IP"
                print("Replace LAN_IP with this computer's local IPv4 address for manual connections.", flush=True)
                print(f"BOX86 server: http://{primary_host}:{server.server_port}{CARD_PATH}", flush=True)
        else:
            primary_host = host
            print(f"BOX86 server: http://{primary_host}:{server.server_port}{CARD_PATH}", flush=True)
        print(f"BOX86 discovery: UDP {DISCOVERY_PORT}", flush=True)
        if source is not None:
            print(f"ap_cmd app stream http://{primary_host}:{server.server_port}{STREAM_PATH}", flush=True)
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            pass


if __name__ == "__main__":
    main()
