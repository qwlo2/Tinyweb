"""Workload definitions shared by the two snapshots. All requests use loopback."""
import hashlib
import json
import os
import secrets
import socket
import subprocess as sp
import time
from concurrent.futures import ThreadPoolExecutor
from http.client import HTTPConnection, HTTPException, parse_headers
from http.cookies import SimpleCookie
from threading import Barrier, Event
from urllib.parse import urlencode

from ab_env import HOST, ROOT, query
from run_benchmark import make_lua_script, parse_wrk_output, percentile

MIB = 1024 ** 2
READ = ("keep", "close", "list", "download", "range")
BATCH = ("unique", "duplicate", "mixed", "slow", "slow_upload")
BOUNDARY = "TinywebBenchmarkBoundary"
FORM = "application/x-www-form-urlencoded"


def check_pipeline(port, cookie):
    """Delay reads of a large static response with two more requests already queued."""
    with socket.create_connection((HOST, port), timeout=15) as sock, sock.makefile("rb") as stream:
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 65536)
        sock.sendall(b"GET /video/xxx.mp4 HTTP/1.1\r\nHo")
        time.sleep(.02)
        sock.sendall(("st: localhost\r\n\r\n"
                      f"GET /file HTTP/1.1\r\nHost: localhost\r\nCookie: session={cookie}\r\n\r\n"
                      "GET /index.html HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n").encode())
        time.sleep(.1)
        for name in ("video/xxx.mp4", None, "index.html"):
            status = stream.readline()
            if not status.startswith(b"HTTP/1.1 200 "):
                raise ValueError(f"流水线响应状态错误 {status[:64]!r}")
            length = int(parse_headers(stream)["Content-Length"])
            if name is None:
                if json.loads(stream.read(length))["files"]:
                    raise ValueError("回归测试后仍有文件记录")
                continue
            with (ROOT / "resources" / name).open("rb") as source:
                for chunk in iter(lambda: source.read(65536), b""):
                    if stream.read(len(chunk)) != chunk:
                        raise ValueError(f"流水线静态响应内容不一致 {name}")
                if source.tell() != length:
                    raise ValueError(f"流水线响应长度不一致 {name}")
        if stream.read(1):
            raise ValueError("Connection close 后出现额外内容")


def paced(parts):
    for part in parts:
        for start in range(0, len(part), 16384):
            if start:
                time.sleep(.004)
            yield part[start:start + 16384]


def request(conn, path, cookie="", body=None, content_type=FORM, headers=None, status=200,
            slow=False):
    fields = {"Connection": "keep-alive", **(headers or {})}
    if cookie:
        fields["Cookie"] = "session=" + cookie
    if body is not None:
        fields["Content-Type"] = content_type
        fields["Content-Length"] = str(sum(map(len, body)))
        if slow:
            body = paced(body)
    conn.request("GET" if body is None else "POST", path, body=body, headers=fields)
    response = conn.getresponse()
    if response.status != status:
        raise ValueError(f"{path} HTTP {response.status}, expected {status}")
    if slow and body is None:
        digest = hashlib.sha256()
        while chunk := response.read(16384):
            digest.update(chunk)
            time.sleep(.004)
        return digest.digest(), response.headers
    return response.read(), response.headers


def register(port, number):
    conn = HTTPConnection(HOST, port, timeout=15)
    try:
        form = urlencode({"username": f"bench{number}", "password": secrets.token_hex(12)})
        _, headers = request(conn, "/register.html", body=[form.encode()])
        cookie = SimpleCookie(headers["Set-Cookie"])["session"].value
        if json.loads(request(conn, "/file", cookie)[0])["files"]:
            raise ValueError("新建测试用户的文件列表非空")
        return cookie
    finally:
        conn.close()


def upload(conn, cookie, name, payload, key, slow=False):
    header = (f'--{BOUNDARY}\r\nContent-Disposition: form-data; name="file"; filename="{name}"'
              '\r\nContent-Type: application/octet-stream\r\n\r\n').encode()
    body = [header, key, memoryview(payload)[len(key):], f"\r\n--{BOUNDARY}--\r\n".encode()]
    request(conn, "/file", cookie, body, f"multipart/form-data; boundary={BOUNDARY}", slow=slow)


def check_file_bindings(port, cookie):
    """Exercise the same SQL handles with changing owners, names and result sizes."""
    other = register(port, 1)
    conn = HTTPConnection(HOST, port, timeout=15)
    try:
        items = [(cookie, "owner's.bin", b"first"),
                 (other, "owner's.bin", b"other" * 1000),
                 (cookie, "b.bin", b"short")]
        for owner, name, data in items:
            upload(conn, owner, name, data, b"")
        for _ in range(4):
            for owner, name, data in items:
                if request(conn, "/file/" + name, owner)[0] != data:
                    raise ValueError("download returned the wrong owner's file or stale data")
        for owner in (cookie, other):
            files = json.loads(request(conn, "/file", owner)[0])["files"]
            expected = [(name, len(data)) for user, name, data in reversed(items) if user == owner]
            if [(f["file_name"], f["file_size"]) for f in files] != expected:
                raise ValueError("file list owner, order or size mismatch")
            # Reusing the connection must not reuse the previous request's identity.
            request(conn, "/file", status=401)
            request(conn, "/file", "invalid-session", status=401)
            for item in files:
                form = urlencode({"file_id": item["file_id"]}).encode()
                request(conn, "/file/delete", owner, [form])
            if json.loads(request(conn, "/file", owner)[0])["files"]:
                raise ValueError("stale file list after deletion")
        _, headers = request(conn, "/logout", other, body=[])
        if "Max-Age=0" not in headers.get("Set-Cookie", ""):
            raise ValueError("退出登录未清除 Cookie")
        request(conn, "/file", other, status=401)
        request(conn, "/file", cookie)
    finally:
        conn.close()


def check_share(port, cookie):
    """Exercise the DB response and the handoff from sharing to the file pool."""
    conn = HTTPConnection(HOST, port, timeout=15)
    try:
        data = bytes(range(256)) * 1025
        upload(conn, cookie, "shared.bin", data, b"")
        form = b"filename=shared.bin&code=false&expire_time=null"
        _, headers = request(conn, "/share", cookie, [form])
        path = "/share/" + headers["Share-Token"]
        password = secrets.token_hex(12)
        for route in ("/register.html", "/login.html", path + "/login"):
            for name, pwd in (("", password), ("checkuser", ""), ("checkuser", password)):
                form = urlencode({"username": name, "password": pwd}).encode()
                valid = bool(name and pwd)
                _, fields = request(conn, route, body=[form], status=200 if valid else 401)
                if ("Set-Cookie" in fields) != valid:
                    raise ValueError(f"{route} 登录状态不匹配")
        wrong = urlencode({"username": "checkuser", "password": password + "x"}).encode()
        request(conn, "/login.html", body=[wrong], status=401)
        request(conn, path, cookie)
        if request(conn, path + "/download", cookie)[0] != data:
            raise ValueError("分享下载内容不一致")
        _, protected = request(conn, "/share", cookie, [b"filename=shared.bin&code=true&expire_time=1"])
        shares = json.loads(request(conn, "/share", cookie)[0])["shares"]
        expected = {headers["Share-Token"]: False, protected["Share-Token"]: True}
        if len(shares) != 2 or {s["share_token"]: s["has_code"] for s in shares} != expected:
            raise ValueError("分享列表的令牌或提取码状态不匹配")
        for share in shares:
            if (share["file_name"] != "shared.bin" or not share["created_at"]
                    or (share["expire_time"] is not None) != share["has_code"]):
                raise ValueError("分享列表的文件名或日期不匹配")
        item, = json.loads(request(conn, "/file", cookie)[0])["files"]
        request(conn, "/file/delete", cookie, [urlencode({"file_id": item["file_id"]}).encode()])
        if json.loads(request(conn, "/share", cookie)[0])["shares"]:
            raise ValueError("删除文件后分享列表未清空")
    finally:
        conn.close()


def check_transfer_boundaries(port, cookie):
    """Check sendfile budget boundaries and Range state on a reused connection."""
    conn = HTTPConnection(HOST, port, timeout=15)
    data = hashlib.shake_256(b"Tinyweb transfer test").digest(524288)
    try:
        sizes = (0, 1, 262143, 262144, 262145, 524288)
        for size in sizes:
            name = f"boundary-{size}.bin"
            upload(conn, cookie, name, data[:size], b"")
            body, fields = request(conn, "/file/" + name, cookie)
            if fields["Content-Length"] != str(size) or body != data[:size]:
                raise ValueError(f"完整下载长度或内容不符 {size}")

        path = "/file/boundary-524288.bin"
        for spec, start, end in (("0-0", 0, 0), ("262143-262144", 262143, 262144),
                                 ("262144-", 262144, 524287), ("-500", 523788, 524287)):
            body, fields = request(conn, path, cookie, headers={"Range": "bytes=" + spec}, status=206)
            if fields["Content-Range"] != f"bytes {start}-{end}/524288" or body != data[start:end + 1]:
                raise ValueError(f"Range 区间或内容不符 {spec}")
        original = conn.sock
        _, fields = request(conn, path, cookie, headers={"Range": "bytes=524288-"}, status=416)
        if fields["Content-Range"] != "bytes */524288":
            raise ValueError("416 响应未提供正确的文件长度")
        body, fields = request(conn, path, cookie)
        if original is None or conn.sock is not original or "Content-Range" in fields or body != data:
            raise ValueError("416 后未在同一连接上恢复完整下载")
        return len(sizes)
    finally:
        conn.close()


def prepare(port, case, users, size, work, sock, list_rows):
    cookies = [register(port, i) for i in range(users)]
    payload = (bytes(range(256)) * ((size + 255) // 256))[:size]
    path = "/index.html"
    headers = {}
    conn = HTTPConnection(HOST, port, timeout=30)
    try:
        if request(conn, path)[0] != (ROOT / "resources/index.html").read_bytes():
            raise ValueError("静态页内容不匹配")
        if case == "close":
            headers["Connection"] = "close"
        if case in ("list", "download", "range", "slow", "duplicate"):
            upload(conn, cookies[0], "seed.bin", payload, b"")
            path = "/file/seed.bin"
            if request(conn, path, cookies[0])[0] != payload:
                raise ValueError("预置文件下载内容不匹配")
            if case == "range":
                headers["Range"] = "bytes=131072-262143"
                data, fields = request(conn, path, cookies[0], headers=headers, status=206)
                if fields["Content-Range"] != f"bytes 131072-262143/{size}" or data != payload[131072:262144]:
                    raise ValueError("Range 响应不匹配")
            if case == "list":
                path = "/file"
                # One real object, multiple directory entries in the private test database.
                names = ["seed.bin"] + [f'项目资料-第"{i:05d}"份-archive.bin' for i in range(1, list_rows)]
                if list_rows > 1:
                    values = ",".join(f"(@uid,0x{name.encode().hex()},@oid)" for name in names[1:])
                    query(sock, f"""USE tinyweb;
                        SELECT user_id, object_id INTO @uid, @oid FROM file;
                        INSERT INTO file(user_id,file_name,object_id) VALUES {values};
                        UPDATE object SET ref_count={list_rows} WHERE object_id=@oid;""")
                files = json.loads(request(conn, path, cookies[0])[0])["files"]
                if len(files) != list_rows or any(
                        item != {"file_id": i, "file_name": name, "file_size": size}
                        for i, (item, name) in enumerate(zip(reversed(files), names), 1)):
                    raise ValueError("预置文件列表不匹配")
    finally:
        conn.close()
    if case in READ:
        lua = work / "load.lua"
        make_lua_script(lua, cookies[0] if path.startswith("/file") else None)
        with lua.open("a") as script:
            for name, value in headers.items():
                script.write(f'wrk.headers["{name}"] = "{value}"\n')
    return cookies, payload, path


def reads(port, path, work, workers, seconds, rate, raw):
    threads = min(4, workers)
    while workers % threads:
        threads -= 1
    cmd = (["wrk2", "-R", str(rate)] if rate else ["wrk"])
    cmd += ["--latency", "-t", str(threads), "-c", str(workers), "-d", f"{seconds}s",
            "--timeout", "10s", "-s", work / "load.lua", f"http://{HOST}:{port}{path}"]
    with raw.open("w") as stream:
        sp.run(cmd, stdout=stream, stderr=sp.STDOUT, check=True, timeout=seconds + 30)
    row = parse_wrk_output(raw.read_text())
    # wrk total_requests counts completed responses; socket errors are separate.
    row["successful_requests"] = row["total_requests"] - row["non_2xx_responses"]
    if row["total_requests"]:
        row["qps"] *= row["successful_requests"] / row["total_requests"]
    row["total_requests"] += row["socket_errors"]
    return row


def contention(port, cookie, payload, uploads, downloads, seconds, pid, root, raw):
    """Independent clients uploading the same object and reading its seed copy."""
    ready = Barrier(uploads + downloads + 1, timeout=15)
    stop = Event()

    def worker(index):
        conn = HTTPConnection(HOST, port, timeout=30)
        samples = []
        try:
            ready.wait()
            while not stop.is_set():
                start = time.perf_counter()
                if index < uploads:
                    upload(conn, cookie, f"copy-{index}-{len(samples)}.bin", payload, b"")
                elif request(conn, "/file/seed.bin", cookie)[0] != payload:
                    raise ValueError("并发下载内容不匹配")
                samples.append((time.perf_counter() - start) * 1000)
        finally:
            conn.close()
        return samples

    tmp_peak = fd_peak = 0
    with ThreadPoolExecutor(max_workers=uploads + downloads) as pool:
        jobs = [pool.submit(worker, i) for i in range(uploads + downloads)]
        try:
            ready.wait()
            begin = time.perf_counter()
            while time.perf_counter() - begin < seconds:
                tmp_peak = max(tmp_peak, len(os.listdir(root / "data/tmp")))
                fd_peak = max(fd_peak, len(os.listdir(f"/proc/{pid}/fd")))
                time.sleep(.01)
        finally:
            stop.set()
        groups = [job.result() for job in jobs]
        elapsed = time.perf_counter() - begin
    raw.write_text(json.dumps(groups))
    if not all(groups):
        raise RuntimeError("存在未完成任何请求的客户端")
    up = [t for group in groups[:uploads] for t in group]
    down = [t for group in groups[uploads:] for t in group]
    count = len(up) + len(down)
    return dict(duration_seconds=elapsed, total_requests=count, successful_requests=count,
                failed_requests=0, qps=count / elapsed, transfer_mib_s=count * len(payload) / MIB / elapsed,
                upload_count=len(up), upload_qps=len(up) / elapsed, download_qps=len(down) / elapsed,
                upload_p99_ms=percentile(up, .99), download_p99_ms=percentile(down, .99),
                tmp_peak=tmp_peak, fd_peak=fd_peak,
                **{f"latency_p{p}_ms": percentile(up + down, p / 100) for p in (50, 95, 99)})


def batch(port, case, cookies, payload, workers, count, phase, raw):
    ready = Barrier(workers + 1, timeout=15)
    expected = hashlib.sha256(payload).digest() if case == "slow" else None
    stages = [None] * count if case == "mixed" else None

    def worker(index):
        cookie = cookies[index % len(cookies)]
        conn = HTTPConnection(HOST, port, timeout=30)
        samples = []
        try:
            ready.wait()
            for seq in range(index, count, workers):
                name = f"{phase}-{seq}.bin"
                key = b"" if case == "duplicate" else f"{phase}-{seq:012}".encode()
                started = time.perf_counter()
                try:
                    if case == "slow":
                        if request(conn, "/file/seed.bin", cookie, slow=True)[0] != expected:
                            raise ValueError("慢读摘要不匹配")
                    else:
                        upload(conn, cookie, name, payload, key, slow=case == "slow_upload")
                    if case == "mixed":
                        uploaded = time.perf_counter()
                        files = json.loads(request(conn, "/file", cookie)[0])["files"]
                        item = next(x for x in files if x["file_name"] == name)
                        listed = time.perf_counter()
                        downloaded = request(conn, "/file/" + name, cookie)[0]
                        if downloaded != key + payload[len(key):]:
                            raise ValueError("混合事务内容不匹配")
                        verified = time.perf_counter()
                        form = urlencode({"file_id": item["file_id"]}).encode()
                        result = request(conn, "/file/delete", cookie, [form])[0]
                        if not json.loads(result)["ok"]:
                            raise ValueError("删除失败")
                    error = ""
                except (OSError, HTTPException, ValueError, StopIteration, KeyError) as exc:
                    error = f"{type(exc).__name__}: {exc}"
                    conn.close()
                finished = time.perf_counter()
                samples.append((seq, (finished - started) * 1000, error))
                if stages is not None and not error:
                    stages[seq] = ((uploaded - started) * 1000, (listed - uploaded) * 1000,
                                   (verified - listed) * 1000, (finished - verified) * 1000)
        finally:
            conn.close()
        return samples

    with ThreadPoolExecutor(max_workers=workers) as pool:
        tasks = [pool.submit(worker, i) for i in range(workers)]
        begin = time.perf_counter()
        ready.wait()
        samples = [sample for task in tasks for sample in task.result()]
        elapsed = time.perf_counter() - begin
    raw.write_text(json.dumps(samples, ensure_ascii=False))
    if stages is not None:
        raw.with_suffix(".stages.json").write_text(json.dumps({
            "columns_ms": ["upload", "list", "download", "delete"], "samples": stages}))
    ok = [duration for _, duration, error in samples if not error]
    success = len(ok)
    return {"duration_seconds": elapsed, "total_requests": count, "successful_requests": success,
            "failed_requests": count - success, "qps": success / elapsed,
            "transfer_mib_s": success * len(payload) * (2 if case == "mixed" else 1) / MIB / elapsed,
            **{f"latency_p{p}_ms": percentile(ok, p / 100) for p in (50, 95, 99)}}
