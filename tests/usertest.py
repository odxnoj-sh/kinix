#!/usr/bin/env python3
"""Work as a normal user: read-only files, may, su, passwd, set-user programs, and an install that fails once."""
from pathlib import Path
import tempfile

from guest import Guest

CD = "-cdrom", "dist/xii-amd64-dev.iso", "-boot", "d", "-monitor", "none", "-nic", "none"
SETUP = "setup-xii --hostname box --root-password rootpw --user alice --user-password Secret1 --may --disk "
FAULT = '[inject-error]\nevent = "write_aio"\nerrno = "5"\nsector = "4096"\nonce = "off"\n'


def main():
    with tempfile.TemporaryDirectory() as tmp:
        for name in "ab":
            with open(f"{tmp}/{name}", "wb") as f:
                f.truncate(200 << 20)
        Path(f"{tmp}/fault").write_text(FAULT)
        with Guest(*CD, "-drive", f"file=blkdebug:{tmp}/fault:{tmp}/a,format=raw,if=ide,index=0,werror=report",
                   "-drive", f"file={tmp}/b,format=raw,if=ide,index=1") as g:
            g.cmd("passwd", b"password: ")
            g.cmd("live", b"password: ")
            g.cmd("live")
            g.cmd("echo 'bob:x:500:500:bob:/tmp:/bin/sh' >>/etc/passwd; su bob", b"$ ")
            g.cmd("su", b"password: ")
            assert "uid 0\n" in g.cmd("live") + g.cmd("id")
            g.cmd("exit", b"$ ")
            g.cmd("exit")
            before = g.cmd("cat /etc/passwd /etc/group /etc/shadow; ls /home")
            assert "installed" not in g.cmd(SETUP + "1")
            assert g.cmd("cat /etc/passwd /etc/group /etc/shadow; ls /home") == before
            assert "XII installed to disk 2.\n" in g.cmd(SETUP + "2")
        with Guest("-drive", f"file={tmp}/b,format=raw,if=ide", "-monitor", "none", "-nic", "none") as g:
            for line in Path("tests/held.c").read_text().splitlines():
                g.cmd("cat >>/tmp/held.c <<'EOF'", b"> ")
                g.cmd(line.replace("\t", " "), b"> ")
                g.cmd("EOF")
            assert "0 inherited\n" in g.cmd("cd /tmp; kcc held.c -o held; ./held")
            g.cmd("printf '#!/bin/sh\\nid\\necho home $HOME\\n' >/bin/job; chmod 755 /bin/job; cd /")

            def user(line, end=b"$ ", limit=60):
                return g.cmd(line, end, limit)

            user("su alice")
            assert "uid 1000\n" in user("cd; id")
            out = user("echo data >a; chmod 444 a; cp a b; cp -p a c; cat b c; stat -c %a b")
            assert out == "data\ndata\n444\n$ ", repr(out)
            out = user("umask 0333; echo new >d; cat d; umask 022; mkdir t; cp a t; tar -cf t.tar t; rm -rf t; tar -xf t.tar; cat t/a")
            assert out == "new\ndata\n$ ", repr(out)
            assert "Permission denied" in user("echo more >>a")
            for target in "root a", ":0 a", "alice /etc/passwd":
                assert "not permitted" in user("chown " + target), target
            assert user("chown alice:1000 a; echo $?") == "0\n$ "
            assert "incorrect password" in user("may id", b"password: ") + user("wrong")
            user("may id", b"password: ")
            out = user("Secret1")
            assert "uid 0\n" in out and "1000" not in out, repr(out)
            user("mkdir evil; printf '#!/bin/sh\\necho evil\\n' >evil/id; cp evil/id evil/job; chmod 755 evil/*; echo 'echo evil' >rc", b"$ ")
            user("PATH=$HOME/evil:$PATH ENV=$HOME/rc may job", b"password: ")
            out = user("Secret1")
            assert "uid 0\n" in out and "home /home\n" in out and "evil" not in out, repr(out)
            user("may evil", b"password: ")
            assert "cannot execute" in user("Secret1")
            user("cp /bin/id mine; chmod 6755 mine; passwd", b"password: ")
            user("Secret1", b"password: ")
            user("Other22", b"password: ")
            user("Other22")
            g.cmd("exit")
            assert "uid 0\n" in g.cmd("id")
            assert g.cmd("cd /home/alice; stat -c %a mine; chown root mine; stat -c '%a %U' mine") == "6755\n755 root\n# "
            assert "alice:$ksha$100000$" in g.cmd("cat /etc/shadow")
            assert "$ksha$100000$" in g.cmd("grep root /etc/shadow")
            old = "$ksha$2048$0011223344556677$" + digest("before", "0011223344556677", 2048)
            g.cmd(f"sed 's/^root:[^:]*/root:{old}/' /etc/shadow >/tmp/s; cp /tmp/s /etc/shadow; su alice", b"$ ")
            user("su", b"password: ")
            assert "uid 0\n" in g.cmd("before") + g.cmd("id")
    print("files, may, su, passwd and set-user bits as a normal user, and a second install after a failed one: PASS")


def digest(password, salt, rounds):
    from hashlib import sha256
    value = sha256(f"{salt}:{password}".encode()).digest()
    for _ in range(rounds):
        value = sha256(value + salt.encode()).digest()
    return value.hex()


if __name__ == "__main__":
    main()
