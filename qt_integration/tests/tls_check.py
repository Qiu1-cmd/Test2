"""Launch a local HTTPS AI fixture and run the Qt certificate/transport test."""

import argparse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import ssl
import subprocess
import tempfile
import threading


def main():
    args = argparse.ArgumentParser(description=__doc__)
    args.add_argument('test_executable', type=Path)
    args.add_argument('--openssl', default='openssl')
    options = args.parse_args()
    seen = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            body = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
            if (self.path != '/v1/chat/completions' or body['model'] != 'tls-mock' or
                    self.headers.get('Authorization') != 'Bearer mock-tls-key'):
                self.send_error(400)
                return
            sample = json.loads(body['messages'][1]['content'])
            seen.append(sample)
            if 'species_evaluations' in sample:
                output = {'evaluation': '本次指标及变化待复核。', 'guidance': '核对历史检测记录。'}
            else:
                output = {'species_evaluations': [
                    {'species': s['name'], 'comment': '请结合后续测量。', 'advice': '核对记录。'}
                    for s in sample['species']
                ]}
            answer = json.dumps({'choices': [{'finish_reason': 'stop', 'message': {
                'content': json.dumps(output, ensure_ascii=False),
            }}]}, ensure_ascii=False).encode()
            self.send_response(200)
            self.send_header('Content-Type', 'application/json')
            self.send_header('Content-Length', str(len(answer)))
            self.end_headers()
            self.wfile.write(answer)

    with tempfile.TemporaryDirectory() as temp:
        ca = Path(temp) / 'ca.pem'
        ca_key = Path(temp) / 'ca.key'
        cert = Path(temp) / 'cert.pem'
        key = Path(temp) / 'key.pem'
        csr = Path(temp) / 'server.csr'
        ext = Path(temp) / 'ext.cnf'
        ext.write_text('subjectAltName=IP:127.0.0.1\nextendedKeyUsage=serverAuth\n', encoding='ascii')
        def openssl(*argv):
            subprocess.run([options.openssl, *map(str, argv)], capture_output=True, check=True, timeout=15)

        openssl('req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-keyout', ca_key, '-out', ca,
                '-days', '2', '-subj', '/CN=Microbe Loopback Test CA', '-addext', 'basicConstraints=critical,CA:TRUE')
        openssl('req', '-new', '-newkey', 'rsa:2048', '-nodes', '-keyout', key, '-out', csr,
                '-subj', '/CN=127.0.0.1')
        openssl('x509', '-req', '-in', csr, '-CA', ca, '-CAkey', ca_key, '-CAcreateserial',
                '-out', cert, '-days', '2', '-extfile', ext)

        with ThreadingHTTPServer(('127.0.0.1', 0), Handler) as server:
            context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            context.minimum_version = ssl.TLSVersion.TLSv1_2
            context.load_cert_chain(cert, key)
            server.socket = context.wrap_socket(server.socket, server_side=True)
            worker = threading.Thread(target=server.serve_forever, daemon=True)
            worker.start()
            env = os.environ.copy()
            env.update(MICROBE_TEST_TLS_URL=f'https://127.0.0.1:{server.server_port}/v1',
                       MICROBE_TEST_TLS_CA=str(ca), NO_PROXY='127.0.0.1,localhost')
            try:
                subprocess.run([str(options.test_executable.resolve()), '-o', '-,txt'], env=env, check=True, timeout=35)
                assert len(seen) == 2 and seen[1].get('species_evaluations')
                print('HTTPS verified: untrusted CA rejected, trusted CA accepted, both AI stages delivered.')
            finally:
                server.shutdown()


if __name__ == '__main__':
    main()
