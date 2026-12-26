#!/usr/bin/env python3
"""Test for scripts/ci/download_artifact.py (CTest `plana_download_artifact_test`): the pieces of a file arrive in their
places, also when one is cut off. The storage is a server on this machine.
"""

import http.server
import pathlib
import sys
import tempfile
import threading
import unittest
from unittest import mock

REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(REPO_ROOT / "scripts" / "ci"))
import download_artifact  # noqa: E402

CONTENT = bytes(range(256)) * 10


class Storage(http.server.BaseHTTPRequestHandler):
    def do_GET(self) -> None:
        first, last = (int(number) for number in self.headers["Range"].removeprefix("bytes=").split("-"))
        piece = CONTENT[first : last + 1]
        self.send_response(206)
        self.send_header("Content-Length", str(len(piece)))
        self.end_headers()
        if first in self.server.to_cut_off:
            self.server.to_cut_off.remove(first)
            piece = piece[: len(piece) // 2]
        self.wfile.write(piece)

    def log_message(self, *arguments) -> None:
        pass


@unittest.skipIf(sys.platform == "win32", "the script runs on Linux only")
class DownloadArtifactTest(unittest.TestCase):
    def download(self, to_cut_off: list[int]) -> bytes:
        with (
            http.server.ThreadingHTTPServer(("127.0.0.1", 0), Storage) as server,
            tempfile.TemporaryDirectory() as directory,
        ):
            server.to_cut_off = to_cut_off
            threading.Thread(target=server.serve_forever, daemon=True).start()
            target = pathlib.Path(directory) / "build.zip"
            with (
                mock.patch.object(download_artifact, "PIECE_BYTES", 1000),
                mock.patch.object(download_artifact, "find_artifact", lambda _: {"size_in_bytes": len(CONTENT)}),
                mock.patch.object(download_artifact, "signed_url", lambda _: f"http://127.0.0.1:{server.server_port}/"),
                mock.patch.object(sys, "argv", ["", "build", str(target)]),
            ):
                self.assertEqual(download_artifact.main(), 0)
            server.shutdown()
            return target.read_bytes()

    def test_the_pieces_make_the_whole_file(self) -> None:
        self.assertEqual(self.download([]), CONTENT)

    def test_a_piece_that_is_cut_off_is_fetched_again(self) -> None:
        self.assertEqual(self.download([1000]), CONTENT)


if __name__ == "__main__":
    unittest.main()
