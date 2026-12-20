"""Force partial download header writes in an isolated LT build."""
from pathlib import Path
import secrets
import tempfile

import ab_env as env
from ab_load import check_transfer_boundaries, register


def main():
    results = env.HERE / "results"
    results.mkdir(exist_ok=True)
    out = Path(tempfile.mkdtemp(prefix="lt-download-", dir=results))
    print(out, flush=True)
    with tempfile.TemporaryDirectory(prefix="tiny-lt-") as directory:
        tmp = Path(directory)
        src = tmp / "src"
        env.snapshot(src, None)
        env.replace_once(src / "src/main.cpp", r"1316,\s*1,\s*60000,", "1316, 0, 60000,")
        # Only limit the syscall's view. The original iovec must retain all unsent bytes.
        env.replace_once(src / "src/httpconn.cpp", r"message\.msg_iov = iov_;", """
        iovec fragment = iov_[0];
        if (flags & MSG_MORE) {
            fragment.iov_len = std::min<size_t>(17, fragment.iov_len);
            message.msg_iov = &fragment;
        } else {
            message.msg_iov = iov_;
        }""")
        ports = env.ports()
        password = secrets.token_hex(16)
        binary = env.build(src, ports, password, 4, out / "build.log")
        with env.databases(tmp, out, ports, password) as sock:
            with env.server(binary, tmp, out / "server.log", ports[0], sock):
                check_transfer_boundaries(ports[0], register(ports[0], 0))
    print("LT partial download headers, full transfers, ranges and 416 recovery passed")


if __name__ == "__main__":
    main()
