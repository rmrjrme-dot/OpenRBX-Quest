from http.server import BaseHTTPRequestHandler, HTTPServer
from pathlib import Path
from shutil import copyfileobj
from urllib.parse import urlsplit


SITE_DIR = Path(__file__).resolve().parent
APK_PATH = SITE_DIR.parent / "app/build/outputs/apk/debug/app-debug.apk"
SURFACE_TEXTURE_PATH = SITE_DIR / "SurfacesStrip.png"


class DownloadHandler(BaseHTTPRequestHandler):
    def do_GET(self):
        path = urlsplit(self.path).path
        if path == "/":
            content = (SITE_DIR / "index.html").read_bytes()
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(content)))
            self.end_headers()
            self.wfile.write(content)
        elif path == "/app-debug.apk" and APK_PATH.is_file():
            self.send_response(200)
            self.send_header("Content-Type", "application/vnd.android.package-archive")
            self.send_header("Content-Length", str(APK_PATH.stat().st_size))
            self.send_header("Content-Disposition", 'attachment; filename="OpenRBX-Quest.apk"')
            self.end_headers()
            with APK_PATH.open("rb") as apk:
                copyfileobj(apk, self.wfile)
        elif path == "/SurfacesStrip.png" and SURFACE_TEXTURE_PATH.is_file():
            self.send_response(200)
            self.send_header("Content-Type", "image/png")
            self.send_header("Content-Length", str(SURFACE_TEXTURE_PATH.stat().st_size))
            self.send_header("Content-Disposition", 'attachment; filename="SurfacesStrip.png"')
            self.end_headers()
            with SURFACE_TEXTURE_PATH.open("rb") as texture:
                copyfileobj(texture, self.wfile)
        else:
            self.send_error(404)

    def log_message(self, format, *args):
        print(f"{self.address_string()} - {format % args}")


HTTPServer(("0.0.0.0", 8000), DownloadHandler).serve_forever()
