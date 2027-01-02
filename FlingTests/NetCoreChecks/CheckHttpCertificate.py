"""Checks that HttpClient refuses a server whose certificate nobody signed.

    python3 CheckHttpCertificate.py <command that runs NetCoreTests> ...

Starts an https server on localhost with TestCertificate.pem, and runs the hidden test [.HttpCertificate] against it.
The name and the dates of the certificate are right, so the only thing wrong with it is who signed it. The key is in
the repo on purpose: it protects nothing.
"""

import os
import socket
import ssl
import subprocess
import sys
import threading


def main() -> int:
    folder = os.path.dirname(os.path.abspath(__file__))
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.load_cert_chain(os.path.join(folder, "TestCertificate.pem"))
    received = []
    connections = []

    def serve(listener: socket.socket) -> None:
        while True:
            try:
                client, _ = listener.accept()
            except OSError:
                return
            connections.append(1)
            client.settimeout(10)
            try:
                with context.wrap_socket(client, server_side=True) as secure:
                    data = secure.recv(4096)
                    if data:
                        received.append(data)
                        secure.sendall(b"HTTP/1.1 200 OK\r\nContent-Length: 0\r\nConnection: close\r\n\r\n")
            except OSError:
                pass  # The client ends the handshake, as it should

    with socket.create_server(("127.0.0.1", 0)) as listener:
        threading.Thread(target=serve, args=(listener,), daemon=True).start()
        port = listener.getsockname()[1]

        # The server works: a client that trusts this certificate gets an answer
        trusting = ssl.create_default_context(cafile=os.path.join(folder, "TestCertificate.pem"))
        with trusting.wrap_socket(socket.create_connection(("127.0.0.1", port)), server_hostname="localhost") as probe:
            probe.sendall(b"probe")
            if not probe.recv(4096).startswith(b"HTTP/1.1 200"):
                print("The test server does not work")
                return 1
        received.clear()
        connections.clear()

        for host in ("localhost", "127.0.0.1"):
            environment = dict(os.environ, FLING_TEST_HTTPS_URL=f"https://{host}:{port}/")
            result = subprocess.run(sys.argv[1:] + ["[.HttpCertificate]"], env=environment, timeout=100)
            if result.returncode != 0:
                return 1

    if not connections:
        print("The client never connected, so nothing was checked")
        return 1
    if received:
        print(f"The client sent a request to a server that it cannot trust: {received}")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
