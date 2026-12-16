"""Linux-only, private Tinyweb build and service fixtures for run_ab.py."""
import hashlib
import os
import re
import signal
import shutil
import socket
import subprocess as sp
import sys
import tarfile
import tempfile
import time
from contextlib import contextmanager, ExitStack
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
SOURCES = ("CMakeLists.txt", "Pool", "buffer", "http", "log", "server", "src", "timer",
           "tests/file_router_test.cpp")
HOST = "127.0.0.1"


def git(*args):
    return sp.check_output(["git", *args], cwd=ROOT, text=True).strip()


def ports():
    with ExitStack() as stack:
        sockets = [stack.enter_context(socket.socket()) for _ in range(3)]
        for sock in sockets:
            sock.bind((HOST, 0))
        return [sock.getsockname()[1] for sock in sockets]


def snapshot(dest, revision):
    dest.mkdir()
    if isinstance(revision, str):
        # Export only the committed build inputs, never the checked-in build tree.
        with tempfile.TemporaryFile() as archive:
            sp.run(["git", "archive", revision, "--", *SOURCES], cwd=ROOT,
                   stdout=archive, check=True)
            archive.seek(0)
            with tarfile.open(fileobj=archive) as bundle:
                bundle.extractall(dest, filter="data")
    else:
        tree = revision or ROOT
        for name in SOURCES:
            source = tree / name
            target = dest / name
            if source.is_dir():
                shutil.copytree(source, target, ignore=shutil.ignore_patterns("*.log", "*.o"))
            else:
                target.parent.mkdir(exist_ok=True)
                shutil.copyfile(source, target)
    digest = hashlib.sha256()
    for path in sorted(dest.rglob("*")):
        if path.is_file():
            digest.update(str(path.relative_to(dest)).encode() + b"\0")
            digest.update(hashlib.sha256(path.read_bytes()).digest())
    return digest.hexdigest()


def replace_once(path, pattern, replacement):
    data, count = re.subn(pattern, replacement, path.read_text())
    if count != 1:
        raise RuntimeError(f"测试副本的端点无法唯一定位，停止构建 {path.name}")
    path.write_text(data)


def build(source, endpoints, password, jobs, log):
    # Only the two disposable copies get the same loopback endpoints.
    http, sql, redis = endpoints
    replace_once(source / "src/main.cpp", r"WebServer server\(\s*1316,",
                 f"WebServer server({http},")
    replace_once(source / "src/main.cpp", r'3306,\s*"tinyweb",\s*"[^"]*",\s*"tinyweb"',
                 f'{sql}, "tinyweb", "{password}", "tinyweb"')
    replace_once(source / "src/webserver.cpp", r'Init\("127\.0\.0\.1",\s*6379,',
                 f'Init("127.0.0.1",{redis},')
    replace_once(source / "src/acceptor.cpp", r"(?m)^([ \t]*sa\.sin_addr\.s_addr=)htonl\(INADDR_ANY\)",
                 r"\1htonl(INADDR_LOOPBACK)")
    (source / "resources").symlink_to(ROOT / "resources", target_is_directory=True)
    out = source / "build"
    with log.open("w") as stream:
        for command in (
            ["cmake", "-S", source, "-B", out, "-DCMAKE_BUILD_TYPE=Release",
             "-DTINYWEB_BUILD_SERVER=ON", "-DBUILD_TESTING=ON"],
            ["cmake", "--build", out, "-j", str(jobs)],
            ["ctest", "--test-dir", out, "-R", r"^file_router\.", "--no-tests=error",
             "--output-on-failure"],
        ):
            sp.run(command, stdout=stream, stderr=sp.STDOUT, check=True)
    if "0 tests failed out of 12" not in log.read_text():
        raise RuntimeError(f"未确认 12 项路由测试，检查 {log}")
    return out / "Tinywebserver"


@contextmanager
def service(command, directory, log, **kwargs):
    with log.open("a") as stream:
        proc = sp.Popen(command, cwd=directory, stdout=stream, stderr=sp.STDOUT,
                        start_new_session=True, **kwargs)
        try:
            yield proc
        finally:
            if proc.poll() is None:
                os.killpg(proc.pid, signal.SIGTERM)
                try:
                    proc.wait(timeout=15)
                except sp.TimeoutExpired:
                    os.killpg(proc.pid, signal.SIGKILL)
                    proc.wait()


def wait_listener(proc, port, log, traced=False):
    # A competing process on the chosen port must never receive test traffic.
    until = time.monotonic() + 30
    while proc.poll() is None and time.monotonic() < until:
        for line in Path("/proc/net/tcp").read_text().splitlines()[1:]:
            fields = line.split()
            if fields[1] == f"0100007F:{port:04X}" and fields[3] == "0A":
                pid = proc.pid
                if traced:
                    children = Path(f"/proc/{pid}/task/{pid}/children").read_text().split()
                    if not children:
                        continue
                    pid = int(children[0])
                for fd in Path(f"/proc/{pid}/fd").iterdir():
                    try:
                        if os.readlink(fd) == f"socket:[{fields[9]}]":
                            return pid
                    except FileNotFoundError:
                        continue
        time.sleep(.05)
    raise RuntimeError(f"本轮子进程未能监听回环端口 {port}，检查 {log}")


@contextmanager
def databases(tmp, result, endpoints, password):
    _, sql_port, redis_port = endpoints
    data = tmp / "mysql"
    sock = tmp / "mysql.sock"
    db_log = result / "mysql.log"
    command = ["mysqld", "--no-defaults", f"--datadir={data}", f"--socket={sock}",
               f"--pid-file={tmp}/mysql.pid", f"--port={sql_port}", f"--bind-address={HOST}",
               "--mysqlx=OFF", "--secure-file-priv=NULL", "--skip-log-bin",
               f"--tmpdir={tmp}", "--skip-name-resolve"]
    with db_log.open("w") as log:
        sp.run([*command, "--initialize-insecure"], cwd=tmp, check=True, stdout=log,
               stderr=sp.STDOUT)
    redis_log = result / "redis.log"
    with service(command, tmp, db_log) as mysql, service(
        ["redis-server", "--port", str(redis_port), "--bind", HOST, "--save", "",
         "--appendonly", "no", "--dir", tmp], tmp, redis_log
    ) as redis:
        wait_listener(mysql, sql_port, db_log)
        wait_listener(redis, redis_port, redis_log)
        schema = (HERE / "ab_schema.sql").read_text()
        schema += f"\nCREATE USER 'tinyweb'@'{HOST}' IDENTIFIED BY '{password}';\n"
        schema += f"GRANT SELECT, INSERT, UPDATE, DELETE ON tinyweb.* TO 'tinyweb'@'{HOST}';"
        query(sock, schema)
        yield sock


def query(sock, sql):
    return sp.check_output(["mysql", "--no-defaults", "--protocol=socket", f"--socket={sock}",
                            "-uroot", "-NB"], text=True, input=sql, timeout=30).strip()


@contextmanager
def server(binary, tmp, log, port, sock, traced=False):
    # This socket belongs to the newly initialized instance under tmp.
    query(sock, "USE tinyweb; TRUNCATE share; TRUNCATE file; TRUNCATE object; TRUNCATE user;")
    with tempfile.TemporaryDirectory(dir=tmp) as directory:
        root = Path(directory)
        (root / "resources").symlink_to(ROOT / "resources", target_is_directory=True)
        env = dict(os.environ, TINYWEB_ROOT=str(root))
        command = [binary]
        if traced:
            calls = "read,write,readv,writev,sendmsg,sendfile,openat,newfstatat,statx,epoll_ctl,fdatasync,fsync,renameat2"
            command = ["strace", "-f", "-qq", "-y", "-ttt", "-s", "0", "-e", f"trace={calls}",
                       "-o", root / "trace", binary]
        with service(command, root, log, env=env) as proc:
            yield wait_listener(proc, port, log, traced), root


def lifecycle(url, token, root, sock, log):
    with log.open("w") as stream:
        result = sp.run([sys.executable, "-E", ROOT / "tests/upload_lifecycle.py", "--base-url", url,
                "--cookie", "session=" + token, "--root", root, "--mysql-socket", sock,
                "--database", "tinyweb"], stdout=stream, stderr=sp.STDOUT,
               timeout=240)
        if result.returncode:
            raise RuntimeError(f"上传生命周期检查失败，检查 {log}")
