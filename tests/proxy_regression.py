"""Loopback-only HTTP proxy integration tests. Pass the proxy_client executable."""

import concurrent.futures
import contextlib
import pathlib
import socket
import ssl
import subprocess
import sys
import tempfile
import time


def request(connection):
    data = b""
    while b"\r\n\r\n" not in data:
        chunk = connection.recv(4096)
        assert chunk, "Connection closed before headers"
        data += chunk
    head, body = data.split(b"\r\n\r\n", 1)
    lines = head.decode().split("\r\n")
    headers = dict(line.split(": ", 1) for line in lines[1:])
    headers = {name.lower(): value for name, value in headers.items()}
    length = int(headers.get("content-length", 0))
    while len(body) < length:
        chunk = connection.recv(4096)
        assert chunk, "Connection closed before body"
        body += chunk
    return lines[0], headers, body


def reply(connection, status="200 OK", body=b"ok", extra=""):
    connection.sendall(
        f"HTTP/1.1 {status}\r\nContent-Type: text/plain\r\nContent-Length: {len(body)}\r\n"
        f"{extra}\r\n".encode() + body
    )


@contextlib.contextmanager
def server(handler, connections=1):
    with socket.socket() as listener, concurrent.futures.ThreadPoolExecutor() as pool:
        listener.bind(("127.0.0.1", 0))
        listener.listen()
        listener.settimeout(8)

        def serve():
            for _ in range(connections):
                connection, _ = listener.accept()
                with connection:
                    connection.settimeout(6)
                    handler(connection)

        future = pool.submit(serve)
        yield listener.getsockname()[1]
        future.result(timeout=10)


def run(target, proxy="", exclusion="", ca="", body="", code=200, expected="ok", mode=""):
    arguments = [sys.argv[1], target, proxy, exclusion, ca, body]
    if mode:
        arguments.append(mode)
    result = subprocess.run(
        arguments,
        capture_output=True, text=True, timeout=10, check=True,
    )
    expected_output = str(code) if expected == "" else f"{code}\n{expected}"
    assert result.stdout.rstrip("\r\n") == expected_output, (result.stdout, result.stderr)


def origin_request(connection, target, body=b""):
    line, headers, received = request(connection)
    assert line == f"{'POST' if body else 'GET'} {target} HTTP/1.1", line
    assert headers["authorization"] == "Bearer origin-only"
    assert "proxy-authorization" not in headers
    assert received == body, received
    return headers


def main():
    with tempfile.TemporaryDirectory(prefix="restgoose-proxy-") as directory:
        certificate = pathlib.Path(directory) / "cert.pem"
        key = pathlib.Path(directory) / "key.pem"
        subprocess.run(
            ["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1",
             "-subj", "/CN=localhost", "-addext", "subjectAltName=DNS:localhost",
             "-keyout", str(key), "-out", str(certificate)],
            check=True, capture_output=True,
        )
        tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        tls.load_cert_chain(certificate, key)

        def direct(connection):
            headers = origin_request(connection, "/fragmented")
            assert headers["host"] in (f"127.0.0.1:{port}", f"localhost:{port}")
            connection.sendall(b"HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\n")
            time.sleep(0.1)
            connection.sendall(b"ok")

        with server(direct) as port:
            run(f"http://127.0.0.1:{port}/fragmented")
        print("PASS: direct fragmented response")

        def busy_request(connection):
            origin_request(connection, "/busy", b"payload")
            reply(connection)

        with server(busy_request, connections=2) as port:
            result = subprocess.run(
                [sys.argv[1], f"http://127.0.0.1:{port}/busy", "", "", "", "payload", "busy"],
                capture_output=True, text=True, timeout=10, check=True,
            )
            assert result.stdout.strip() == "busy regression passed", (result.stdout, result.stderr)
        print("PASS: busy synchronous runs and queued cancellation preserve responses")

        def secure_direct(connection):
            with tls.wrap_socket(connection, server_side=True) as secure:
                direct(secure)

        with server(secure_direct) as port:
            run(f"https://localhost:{port}/fragmented", ca=str(certificate))
        print("PASS: direct HTTPS fragmented response")

        def forward(connection):
            line, headers, body = request(connection)
            assert line == "POST http://origin.invalid:8080/api HTTP/1.1"
            assert headers["host"] == "origin.invalid:8080"
            assert headers["proxy-authorization"] == "Basic proxy-only"
            assert body == b"payload"
            reply(connection)

        with server(forward) as port:
            run("http://origin.invalid:8080/api", f"http://127.0.0.1:{port}", body="payload")
        print("PASS: HTTP forward proxy, nondefault Host port and POST")

        redirect_hops = 0

        def redirect_credentials(connection):
            nonlocal redirect_hops
            redirect_hops += 1
            _, headers, _ = request(connection)
            assert headers["proxy-authorization"] == "Basic proxy-only"
            if redirect_hops <= 2:
                assert headers["authorization"] == "Bearer origin-only"
                assert headers["cookie"] == "session=origin-only"
                assert headers["cookie2"] == "legacy=origin-only"
            else:
                assert "authorization" not in headers
                assert "cookie" not in headers
                assert "cookie2" not in headers

            locations = {
                1: "http://ORIGIN.invalid/same",
                2: "http://other.invalid/cross",
                3: "http://origin.invalid/back",
            }
            if redirect_hops in locations:
                reply(connection, "302 Found", b"", f"Location: {locations[redirect_hops]}\r\n")
            else:
                reply(connection)

        with server(redirect_credentials, connections=5) as port:
            result = subprocess.run(
                [sys.argv[1], "http://origin.invalid:80/start", f"http://127.0.0.1:{port}",
                 "", "", "", "repeat"],
                capture_output=True, text=True, timeout=10, check=True,
            )
            assert result.stdout.strip() == "200\nok", (result.stdout, result.stderr)
        assert redirect_hops == 5
        print("PASS: safe redirects strip cross-origin headers across hops and client reuse")

        def cross_origin_redirect(connection):
            line, _, body = request(connection)
            assert line == "GET http://origin.invalid/start HTTP/1.1"
            assert body == b""
            reply(connection, "302 Found", b"redirect-body",
                  "Location: http://other.invalid/destination\r\n")

        with server(cross_origin_redirect) as port:
            run("http://origin.invalid/start", f"http://127.0.0.1:{port}",
                code=302, expected="redirect-body")
        print("PASS: default same-origin policy returns cross-origin redirect responses")

        def never_redirect(connection):
            line, _, body = request(connection)
            assert line == "GET http://origin.invalid/start HTTP/1.1"
            assert body == b""
            reply(connection, "302 Found", b"not-followed", "Location: /next\r\n")

        with server(never_redirect) as port:
            run("http://origin.invalid/start", f"http://127.0.0.1:{port}",
                code=302, expected="not-followed", mode="never")
        print("PASS: never policy returns same-origin redirect responses")

        safe_hops = 0

        def safe_redirect(connection):
            nonlocal safe_hops
            safe_hops += 1
            line, headers, body = request(connection)
            assert body == b""
            if safe_hops == 1:
                assert line == "GET http://origin.invalid/start HTTP/1.1"
                reply(connection, "302 Found", b"", "Location: http://other.invalid/destination\r\n")
            else:
                assert line == "GET http://other.invalid/destination HTTP/1.1"
                assert headers["proxy-authorization"] == "Basic proxy-only"
                assert not {"authorization", "cookie", "cookie2", "x-trace"} & headers.keys()
                reply(connection)

        with server(safe_redirect, connections=2) as port:
            run("http://origin.invalid/start", f"http://127.0.0.1:{port}", mode="safe")
        assert safe_hops == 2
        print("PASS: safe policy follows cross-origin GET without custom headers")

        def safe_post_redirect(connection):
            line, _, body = request(connection)
            assert line == "POST http://origin.invalid/start HTTP/1.1"
            assert body == b"payload"
            reply(connection, "302 Found", b"post-not-followed",
                  "Location: http://other.invalid/destination\r\n")

        with server(safe_post_redirect) as port:
            run("http://origin.invalid/start", f"http://127.0.0.1:{port}",
                body="payload", code=302, expected="post-not-followed", mode="safe")
        print("PASS: safe policy does not replay a body across origins")

        head_hops = 0

        def safe_head_redirect(connection):
            nonlocal head_hops
            head_hops += 1
            line, headers, body = request(connection)
            assert body == b""
            if head_hops == 1:
                assert line == "HEAD http://origin.invalid/start HTTP/1.1"
                reply(connection, "302 Found", b"", "Location: http://other.invalid/destination\r\n")
            else:
                assert line == "HEAD http://other.invalid/destination HTTP/1.1"
                assert not {"authorization", "cookie", "cookie2", "x-trace"} & headers.keys()
                reply(connection, body=b"")

        with server(safe_head_redirect, connections=2) as port:
            run("http://origin.invalid/start", f"http://127.0.0.1:{port}",
                code=200, expected="", mode="head")
        assert head_hops == 2
        print("PASS: safe policy follows cross-origin HEAD without custom headers")

        scheme_hops = 0

        def scheme_redirect(connection):
            nonlocal scheme_hops
            scheme_hops += 1
            if scheme_hops == 1:
                line, headers, _ = request(connection)
                assert line == "GET http://localhost:8443/start HTTP/1.1"
                assert headers["authorization"] == "Bearer origin-only"
                reply(connection, "302 Found", b"", "Location: https://localhost:8443/next\r\n")
            else:
                line, headers, _ = request(connection)
                assert line == "CONNECT localhost:8443 HTTP/1.1"
                assert headers["proxy-authorization"] == "Basic proxy-only"
                connection.sendall(b"HTTP/1.1 200 Connection Established\r\n\r\n")
                with tls.wrap_socket(connection, server_side=True) as secure:
                    line, headers, _ = request(secure)
                    assert line == "GET /next HTTP/1.1"
                    assert not {"authorization", "cookie", "cookie2"} & headers.keys()
                    reply(secure)

        with server(scheme_redirect, connections=2) as port:
            run("http://localhost:8443/start", f"http://127.0.0.1:{port}",
                ca=str(certificate), mode="safe")
        assert scheme_hops == 2
        print("PASS: scheme change strips credentials while preserving proxy authentication")

        downgrade_hops = 0

        def downgrade_redirect(connection):
            nonlocal downgrade_hops
            downgrade_hops += 1
            line, headers, _ = request(connection)
            assert headers["proxy-authorization"] == "Basic proxy-only"
            if downgrade_hops == 1:
                assert line == "CONNECT localhost:8443 HTTP/1.1"
                connection.sendall(b"HTTP/1.1 200 Connection Established\r\n\r\n")
                with tls.wrap_socket(connection, server_side=True) as secure:
                    origin_request(secure, "/start")
                    reply(secure, "302 Found", b"", "Location: http://localhost:8443/next\r\n")
            else:
                assert line == "GET http://localhost:8443/next HTTP/1.1"
                assert not {"authorization", "cookie", "cookie2"} & headers.keys()
                reply(connection)

        with server(downgrade_redirect, connections=2) as port:
            run("https://localhost:8443/start", f"http://127.0.0.1:{port}",
                ca=str(certificate), mode="safe")
        assert downgrade_hops == 2
        print("PASS: HTTPS-to-HTTP redirect does not forward origin credentials")

        def secure_forward(connection):
            with tls.wrap_socket(connection, server_side=True) as secure:
                forward(secure)

        with server(secure_forward) as port:
            run("http://origin.invalid:8080/api", f"https://localhost:{port}",
                ca=str(certificate), body="payload")
        print("PASS: HTTPS proxy to HTTP destination")

        def tunnel(connection, *, information=False, length=False, redirect=False):
            line, headers, body = request(connection)
            assert line == "CONNECT localhost:8443 HTTP/1.1", line
            assert headers["host"] == "localhost:8443"
            assert headers["proxy-authorization"] == "Basic proxy-only"
            assert "authorization" not in headers
            assert body == b""
            response = b"HTTP/1.1 100 Continue\r\n\r\n" if information else b""
            response += b"HTTP/1.1 200 Connection Established\r\n"
            response += b"Content-Length: 0\r\n" if length else b""
            connection.sendall(response[:15])
            time.sleep(0.02)
            connection.sendall(response[15:] + b"\r\n")
            with tls.wrap_socket(connection, server_side=True) as secure:
                headers = origin_request(secure, "/api", b"payload")
                assert headers["host"] == "localhost:8443"
                if redirect:
                    reply(secure, "302 Found", b"", "Location: /next\r\nX-Old: stale\r\n")
                else:
                    reply(secure)

        for ca in (str(certificate), "ignore"):
            with server(tunnel) as port:
                run("https://localhost:8443/api", f"http://127.0.0.1:{port}", ca=ca, body="payload")
        print("PASS: header-only CONNECT, destination TLS CA/ignore modes and POST")

        with server(lambda connection: tunnel(connection, information=True, length=True)) as port:
            run("https://localhost:8443/api", f"http://127.0.0.1:{port}",
                ca=str(certificate), body="payload")
        print("PASS: informational response and Content-Length: 0 CONNECT")

        requests = 0

        def redirected(connection):
            nonlocal requests
            requests += 1
            if requests == 1:
                tunnel(connection, redirect=True)
            else:
                line, _, _ = request(connection)
                assert line == "CONNECT localhost:8443 HTTP/1.1"
                connection.sendall(b"HTTP/1.1 200 Connection Established\r\n\r\n")
                with tls.wrap_socket(connection, server_side=True) as secure:
                    origin_request(secure, "/next", b"payload")
                    reply(secure)

        with server(redirected, connections=2) as port:
            run("https://localhost:8443/api", f"http://127.0.0.1:{port}",
                ca=str(certificate), body="payload")
        print("PASS: redirected HTTPS POST establishes a new tunnel and replays body")

        def rejected(connection):
            request(connection)
            reply(connection, "407 Proxy Authentication Required", b"proxy denied")

        with server(rejected) as port:
            run("https://localhost:8443/api", f"http://127.0.0.1:{port}",
                code=407, expected="proxy denied")
        print("PASS: proxy rejection status and body")

        def interrupted_tls(connection):
            request(connection)
            connection.sendall(b"HTTP/1.1 200 Connection Established\r\n\r\n")
            assert connection.recv(1) == b"\x16", "Expected a TLS ClientHello, not origin data"

        with server(interrupted_tls) as port:
            result = subprocess.run(
                [sys.argv[1], "https://localhost:8443/api", f"http://127.0.0.1:{port}",
                 "", str(certificate), "payload"],
                capture_output=True, text=True, timeout=10, check=True,
            )
            assert result.stdout.startswith("2\n"), result.stdout
        print("PASS: interrupted TLS handshake returns a connection error")

        with server(direct) as port:
            run(f"http://127.0.0.1:{port}/fragmented", "http://127.0.0.1:1", "127.0.0.1")
        print("PASS: hostname exclusion bypasses proxy")

        result = subprocess.run(
            [sys.argv[1], "https://localhost/api", "https://localhost:1", "", "", ""],
            capture_output=True, text=True, timeout=5, check=True,
        )
        assert "HTTPS destinations through HTTPS proxies are not supported" in result.stdout
        print("PASS: nested TLS explicitly rejected before connection")


if __name__ == "__main__":
    main()
