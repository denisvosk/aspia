"""Loopback-only update server for the isolated Windows CI upgrade test."""
import argparse
import json
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, urlsplit
from update_metadata import encode_update_metadata

def main():
    p = argparse.ArgumentParser()
    p.add_argument('--msi', required=True, type=Path)
    p.add_argument('--arch', required=True, choices=['x86', 'x86_64'])
    p.add_argument('--version', required=True)
    p.add_argument('--ready', required=True, type=Path)
    p.add_argument('--requests', required=True, type=Path)
    p.add_argument('--probe-only', action='store_true',
                   help='Record the download request but withhold the MSI body for diagnosis.')
    args = p.parse_args()
    payload = args.msi.read_bytes()
    class Handler(BaseHTTPRequestHandler):
        def do_GET(self):
            u = urlsplit(self.path)
            q = parse_qs(u.query)
            with args.requests.open('a', encoding='utf-8') as log:
                log.write(json.dumps({'path': u.path, 'query': q}) + '\n')
            if u.path == '/update.php':
                if (q.get('package') == ['host'] and len(q.get('version', [])) == 1
                        and q.get('os') == ['windows'] and q.get('arch') == [args.arch]):
                    body = encode_update_metadata(
                        args.version, 'CI automatic upgrade',
                        f'http://127.0.0.1:{self.server.server_port}/host.msi')
                else:
                    body = b'<no-update/>'
                mime = 'application/xml'
            elif u.path == '/host.msi':
                body, mime = payload, 'application/octet-stream'
            else:
                self.send_error(404)
                return
            self.send_response(200)
            self.send_header('Content-Type', mime)
            self.send_header('Content-Length', str(len(body)))
            self.send_header('Cache-Control', 'no-store')
            self.end_headers()
            if args.probe_only and u.path == '/host.msi':
                # The diagnostic stops the service before shutting this server down.
                # Never deliver a different-version package as a candidate upgrade.
                time.sleep(45)
                self.close_connection = True
                return
            self.wfile.write(body)
        def log_message(self, *args):
            pass
    server = ThreadingHTTPServer(('127.0.0.1', 0), Handler)
    args.ready.write_text(json.dumps({'origin': f'http://127.0.0.1:{server.server_port}'}))
    server.serve_forever()

if __name__ == '__main__':
    main()
