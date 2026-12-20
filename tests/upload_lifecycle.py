"""Run against a disposable Tinyweb database with a UNIQUE(user_id, file_name) constraint."""
import argparse
import hashlib
import json
import subprocess
import time
import uuid
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from threading import Barrier
from http.client import HTTPConnection
from urllib.parse import urlencode, urlsplit


def run(base_url, cookie, root, mysql_socket, database):
    tag = uuid.uuid4().hex
    data = tag.encode()
    digest = hashlib.sha256(data).hexdigest()
    mysql = ["mysql", "--no-defaults", "--protocol=socket", f"--socket={mysql_socket}",
             "-uroot", "-NB", database]

    def sql(query):
        return subprocess.check_output(mysql + ["-e", query], text=True).strip()

    def request(path, body=None, content_type="application/x-www-form-urlencoded"):
        conn = HTTPConnection(urlsplit(base_url).netloc, timeout=15)
        try:
            conn.request("GET" if body is None else "POST", path, body=body,
                         headers={"Connection": "close", "Cookie": cookie, "Content-Type": content_type})
            response = conn.getresponse()
            return response.status, response.read()
        finally:
            conn.close()

    content_type = "multipart/form-data; boundary=TinywebRegressionBoundary"

    def part(name, content):
        return (f'--TinywebRegressionBoundary\r\nContent-Disposition: form-data; name="file"; filename="{name}"\r\n'
                'Content-Type: application/octet-stream\r\n\r\n').encode() + content

    def upload(name, content):
        body = part(name, content) + b"\r\n--TinywebRegressionBoundary--\r\n"
        return request("/file", body, content_type)[0]

    name = tag + ".bin"
    # Keep the first writer open while a second request tries the same temporary path.
    first = HTTPConnection(urlsplit(base_url).netloc, timeout=15)
    try:
        prefix = part(name, data * 256)
        first.request("POST", "/file", body=prefix, headers={
            "Cookie": cookie, "Content-Type": content_type, "Content-Length": str(len(prefix) + 4096)})
        deadline = time.monotonic() + 5
        while True:
            temp = next((root / "data/tmp").glob("*_" + name), None)
            if temp and temp.stat().st_size >= len(data):
                break
            assert time.monotonic() < deadline, "partial upload never started writing"
            time.sleep(.01)
        inode = temp.stat().st_ino
        assert upload(name, b"competing writer") == 500
        assert temp.stat().st_ino == inode and temp.read_bytes().startswith(data)
    finally:
        first.close()
    deadline = time.monotonic() + 5
    while temp.exists():
        assert time.monotonic() < deadline, "aborted upload left a temporary file"
        time.sleep(.01)
    assert sql(f"SELECT COUNT(*) FROM `file` WHERE file_name='{name}'") == "0"
    print("exclusive temporary ownership and interrupted upload cleanup passed")
    status = upload(name, data)
    assert status == 200, status
    duplicate = tag + "-duplicate.bin"
    with ThreadPoolExecutor(max_workers=2) as pool:
        # Hold the object row until the duplicate upload reaches its database update.
        with subprocess.Popen(mysql + ["--unbuffered"], stdin=subprocess.PIPE,
                              stdout=subprocess.PIPE, text=True) as locker:
            locker.stdin.write(f"START TRANSACTION; SELECT object_id FROM object "
                               f"WHERE content_hash='{digest}' FOR UPDATE;\n")
            locker.stdin.flush()
            assert locker.stdout.readline().strip().isdigit()
            try:
                future = pool.submit(upload, duplicate, data)
                deadline = time.monotonic() + 8
                while not int(sql("SELECT COUNT(*) FROM information_schema.processlist "
                                  "WHERE info LIKE 'INSERT INTO object %'")):
                    assert time.monotonic() < deadline, "duplicate did not reach the locked row"
                    time.sleep(.03)
                assert not list((root / "data/tmp").glob("*_" + duplicate))
            finally:
                locker.stdin.write("ROLLBACK;\n")
                locker.stdin.close()
        assert future.result() == 200
        def file_id(filename):
            items = json.loads(request("/file")[1])["files"]
            return next(item["file_id"] for item in items if item["file_name"] == filename)

        def delete(ident):
            return request("/file/delete", urlencode({"file_id": ident}).encode())[0]
        assert delete(file_id(duplicate)) == 200
        # A duplicate followed by new content must start a fresh file and hash in the same request.
        second = tag + "-second.bin"
        body = (part(duplicate, data) + b"\r\n" + part(second, data + b"second")
                + b"\r\n--TinywebRegressionBoundary--\r\n")
        assert request("/file", body, content_type)[0] == 200
        for filename, content in ((duplicate, data), (second, data + b"second")):
            assert request("/file/" + filename) == (200, content)
            assert delete(file_id(filename)) == 200
        print("multipart duplicate and fresh file in one request passed")

        # Concurrent publications must each link exactly once while readers make progress.
        copies = [f"{tag}-copy-{i}.bin" for i in range(12)]
        gate = Barrier(16, timeout=10)

        def contend(index):
            gate.wait()
            if index < len(copies):
                assert upload(copies[index], data) == 200
            else:
                assert request("/file/" + name) == (200, data)

        with ThreadPoolExecutor(max_workers=16) as clients:
            list(clients.map(contend, range(16)))
        assert sql(f"SELECT ref_count FROM object WHERE content_hash='{digest}'") == "13"
        assert not list((root / "data/tmp").glob("*_" + tag + "-copy-*"))
        for copy in copies:
            assert delete(file_id(copy)) == 200
        rejected = data + b"other content"
        assert upload(name, rejected) == 500
        failed_hash = hashlib.sha256(rejected).hexdigest()
        assert not (root / "data/object" / failed_hash[:2] / failed_hash[2:4] / failed_hash).exists()
        assert sql(f"SELECT COUNT(*) FROM object WHERE content_hash='{failed_hash}'") == "0"
        assert upload(name, data) == 500
        assert sql(f"SELECT ref_count FROM object WHERE content_hash='{digest}'") == "1"
        assert request("/file/" + name) == (200, data)
        for i in range(25):
            old_id = file_id(name)
            next_name = f"{tag}-{i}.bin"
            start = Barrier(2)
            def publish():
                start.wait()
                return upload(next_name, data)
            future = pool.submit(publish)
            start.wait()
            assert delete(old_id) == 200 and future.result() == 200
            assert request("/file/" + next_name) == (200, data)
            assert sql(f"SELECT ref_count FROM object WHERE content_hash='{digest}'") == "1"
            name = next_name
        assert delete(file_id(name)) == 200
        assert sql(f"SELECT COUNT(*) FROM object WHERE content_hash='{digest}'") == "0"
        assert not (root / "data/object" / digest[:2] / digest[2:4] / digest).exists()
    print("duplicate released before SQL, new/existing object rollback, 25 delete/upload races passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ("base-url", "cookie", "root", "mysql-socket", "database"):
        parser.add_argument("--" + arg, required=True)
    args = parser.parse_args()
    run(args.base_url, args.cookie, Path(args.root), args.mysql_socket, args.database)
