import base64
import hashlib
import os
import socket
import struct
import subprocess
import tempfile
import time
import unittest


ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
SERVER = os.path.join(ROOT, "build", "chat_server")
CLIENT = os.path.join(ROOT, "build", "chat_client")


def free_port():
    sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    sock.bind(("127.0.0.1", 0))
    port = sock.getsockname()[1]
    sock.close()
    return port


def percent_encode(value):
    safe = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_.~"
    data = value.encode("utf-8") if isinstance(value, str) else value
    out = []
    for byte in data:
        if byte in safe:
            out.append(chr(byte))
        else:
            out.append("%{:02X}".format(byte))
    return "".join(out)


def percent_decode(value):
    data = bytearray()
    i = 0
    while i < len(value):
        if value[i] != "%":
            data.append(ord(value[i]))
            i += 1
        else:
            data.append(int(value[i + 1 : i + 3], 16))
            i += 3
    return data.decode("utf-8")


def encode_frame(fields):
    lines = ["CHAT/1"]
    for key in sorted(fields.keys()):
        lines.append("{}={}".format(key, percent_encode(str(fields[key]))))
    return ("\n".join(lines) + "\n").encode("utf-8")


def decode_frame(payload):
    text = payload.decode("utf-8")
    lines = text.splitlines()
    if not lines or lines[0] != "CHAT/1":
        raise AssertionError("bad protocol payload: {!r}".format(text))
    fields = {}
    for line in lines[1:]:
        if not line:
            continue
        key, value = line.split("=", 1)
        fields[key] = percent_decode(value)
    return fields


def recv_exact(sock, size):
    data = bytearray()
    while len(data) < size:
        chunk = sock.recv(size - len(data))
        if not chunk:
            raise EOFError("socket closed")
        data.extend(chunk)
    return bytes(data)


class ProtoClient:
    def __init__(self, port):
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=2)
        self.sock.settimeout(2)
        self.next_id = 1

    def close(self):
        self.sock.close()

    def send_fields(self, fields):
        payload = encode_frame(fields)
        self.sock.sendall(struct.pack("!I", len(payload)) + payload)

    def recv(self):
        header = recv_exact(self.sock, 4)
        size = struct.unpack("!I", header)[0]
        payload = recv_exact(self.sock, size)
        return decode_frame(payload)

    def request(self, command, **fields):
        request_id = "t{}".format(self.next_id)
        self.next_id += 1
        request = {
            "type": "REQUEST",
            "version": "1",
            "request_id": request_id,
            "command": command,
        }
        request.update(fields)
        self.send_fields(request)
        while True:
            frame = self.recv()
            if frame.get("type") == "RESPONSE" and frame.get("request_id") == request_id:
                return frame

    def recv_event(self, name=None):
        deadline = time.time() + 2
        while time.time() < deadline:
            frame = self.recv()
            if frame.get("type") != "EVENT":
                continue
            if name is None or frame.get("event") == name:
                return frame
        raise AssertionError("event not received: {}".format(name))


class ChatroomIntegrationTest(unittest.TestCase):
    def setUp(self):
        self.port = free_port()
        self.server = subprocess.Popen(
            [SERVER, "--host", "127.0.0.1", "--port", str(self.port)],
            cwd=ROOT,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )
        deadline = time.time() + 5
        while time.time() < deadline:
            try:
                sock = socket.create_connection(("127.0.0.1", self.port), timeout=0.2)
                sock.close()
                return
            except OSError:
                if self.server.poll() is not None:
                    stdout, stderr = self.server.communicate(timeout=1)
                    raise AssertionError("server exited\nstdout={}\nstderr={}".format(stdout, stderr))
                time.sleep(0.05)
        raise AssertionError("server did not start")

    def tearDown(self):
        self.server.terminate()
        try:
            self.server.communicate(timeout=2)
        except subprocess.TimeoutExpired:
            self.server.kill()
            self.server.communicate(timeout=2)

    def test_chat_features_and_file_transfer(self):
        alice = ProtoClient(self.port)
        bob = ProtoClient(self.port)
        try:
            self.assertEqual("201", alice.request("REGISTER", user="alice", password="pw1")["code"])
            self.assertEqual("201", bob.request("REGISTER", user="bob", password="pw2")["code"])
            self.assertEqual("409", alice.request("REGISTER", user="alice", password="pw1")["code"])

            self.assertEqual("200", alice.request("LOGIN", user="alice", password="pw1")["code"])
            self.assertEqual("200", bob.request("LOGIN", user="bob", password="pw2")["code"])
            self.assertEqual("200", alice.request("JOIN", room="general")["code"])
            self.assertEqual("200", bob.request("JOIN", room="general")["code"])

            send = alice.request("SEND", room="general", text="hello bob", mentions="bob")
            self.assertEqual("201", send["code"])
            message_id = send["message_id"]
            bob_message = bob.recv_event("MESSAGE")
            self.assertEqual(message_id, bob_message["message_id"])
            self.assertEqual("alice", bob_message["sender"])
            self.assertEqual("bob", bob_message["mentions"])

            quote = alice.request("SEND", room="general", text="quoted reply", quote_id=message_id)
            self.assertEqual("201", quote["code"])
            quoted_event = bob.recv_event("MESSAGE")
            self.assertEqual(message_id, quoted_event["quote_id"])

            self.assertEqual("201", alice.request("CREATE", room="archive")["code"])
            forwarded = alice.request("FORWARD", message_id=quote["message_id"], target_room="archive")
            self.assertEqual("201", forwarded["code"])
            alice_forward_event = alice.recv_event("MESSAGE")
            self.assertEqual("forward", alice_forward_event["kind"])
            self.assertEqual(quote["message_id"], alice_forward_event["forward_from"])

            recall = alice.request("RECALL", message_id=message_id)
            self.assertEqual("200", recall["code"])
            recalled_event = bob.recv_event("RECALL")
            self.assertEqual(message_id, recalled_event["message_id"])

            payload = b"line1\nline2\nline3\nline4\n"
            checksum = hashlib.sha256(payload).hexdigest()
            offer = alice.request(
                "FILE_OFFER",
                room="general",
                filename="sample.txt",
                size=str(len(payload)),
                checksum=checksum,
            )
            self.assertEqual("201", offer["code"])
            transfer_id = offer["transfer_id"]
            bob_offer = bob.recv_event("FILE_OFFER")
            self.assertEqual(transfer_id, bob_offer["transfer_id"])

            chunk = alice.request(
                "FILE_CHUNK",
                transfer_id=transfer_id,
                seq="0",
                data=base64.b64encode(payload).decode("ascii"),
            )
            self.assertEqual("200", chunk["code"])
            done = alice.request("FILE_DONE", transfer_id=transfer_id)
            self.assertEqual("200", done["code"])
            file_message_id = done["message_id"]
            bob_done = bob.recv_event("FILE_DONE")
            self.assertEqual(file_message_id, bob_done["message_id"])
            self.assertEqual(checksum, bob_done["checksum"])

            info = bob.request("FILE_INFO", file_id=file_message_id)
            self.assertEqual("200", info["code"])
            self.assertEqual("sample.txt", info["filename"])
            self.assertEqual(str(len(payload)), info["size"])
            self.assertEqual("text", info["format"])
            self.assertEqual("line1\nline2\nline3", info["preview"])

            downloaded = bob.request("FILE_GET", file_id=file_message_id)
            self.assertEqual("200", downloaded["code"])
            self.assertEqual("base64url", downloaded["data_encoding"])
            self.assertEqual(payload, base64.urlsafe_b64decode(downloaded["data"]))

            binary_payload = b"\x00\x01binary"
            binary_checksum = hashlib.sha256(binary_payload).hexdigest()
            binary_offer = alice.request(
                "FILE_OFFER",
                room="general",
                filename="blob.bin",
                size=str(len(binary_payload)),
                checksum=binary_checksum,
            )
            self.assertEqual("201", binary_offer["code"])
            binary_transfer_id = binary_offer["transfer_id"]
            self.assertEqual(
                "200",
                alice.request(
                    "FILE_CHUNK",
                    transfer_id=binary_transfer_id,
                    seq="0",
                    data=base64.b64encode(binary_payload).decode("ascii"),
                )["code"],
            )
            binary_done = alice.request("FILE_DONE", transfer_id=binary_transfer_id)
            self.assertEqual("200", binary_done["code"])
            binary_info = bob.request("FILE_INFO", file_id=binary_done["message_id"])
            self.assertEqual("200", binary_info["code"])
            self.assertEqual("binary", binary_info["format"])
            self.assertEqual("unsupported binary format", binary_info["message"])
            self.assertNotIn("preview", binary_info)
            binary_downloaded = bob.request("FILE_GET", file_id=binary_done["message_id"])
            self.assertEqual("200", binary_downloaded["code"])
            self.assertEqual("base64url", binary_downloaded["data_encoding"])
            self.assertEqual(binary_payload, base64.urlsafe_b64decode(binary_downloaded["data"]))

            script_path = None
            saved_path = None
            try:
                with tempfile.NamedTemporaryFile("w", delete=False) as script:
                    script_path = script.name
                    saved = tempfile.NamedTemporaryFile(delete=False)
                    saved_path = saved.name
                    saved.close()
                    script.write("/register carol pw3\n")
                    script.write("/login carol pw3\n")
                    script.write("/fileinfo {}\n".format(file_message_id))
                    script.write("/save {} {}\n".format(file_message_id, saved_path))

                process = subprocess.Popen(
                    [CLIENT, "--host", "127.0.0.1", "--port", str(self.port), "--script", script_path],
                    cwd=ROOT,
                    stdout=subprocess.PIPE,
                    stderr=subprocess.PIPE,
                    text=True,
                )
                stdout, stderr = process.communicate(timeout=5)
                self.assertEqual(0, process.returncode, "stdout={}\nstderr={}".format(stdout, stderr))
                self.assertIn("filename=sample.txt", stdout)
                self.assertIn("first_lines:\nline1\nline2\nline3", stdout)
                self.assertIn("saved {} to {}".format(file_message_id, saved_path), stdout)
                with open(saved_path, "rb") as saved_file:
                    self.assertEqual(payload, saved_file.read())
            finally:
                if script_path is not None:
                    os.unlink(script_path)
                if saved_path is not None:
                    os.unlink(saved_path)

            custom = alice.request("CUSTOM", name="PING", data="hello")
            self.assertEqual("200", custom["code"])
            self.assertEqual("PING", custom["name"])
            self.assertEqual("hello", custom["data"])
        finally:
            alice.close()
            bob.close()

    def test_room_create_join_leave_and_multi_room_membership(self):
        alice = ProtoClient(self.port)
        bob = ProtoClient(self.port)
        try:
            self.assertEqual("201", alice.request("REGISTER", user="alice", password="pw1")["code"])
            self.assertEqual("201", bob.request("REGISTER", user="bob", password="pw2")["code"])
            self.assertEqual("200", alice.request("LOGIN", user="alice", password="pw1")["code"])
            self.assertEqual("200", bob.request("LOGIN", user="bob", password="pw2")["code"])

            self.assertEqual("404", bob.request("JOIN", room="project")["code"])
            created = alice.request("CREATE", room="project")
            self.assertEqual("201", created["code"])
            self.assertEqual("project", created["room"])
            self.assertEqual("409", bob.request("CREATE", room="project")["code"])

            project_send = alice.request("SEND", room="project", text="project hello")
            self.assertEqual("201", project_send["code"])

            self.assertEqual("200", bob.request("JOIN", room="project")["code"])
            project_send = alice.request("SEND", room="project", text="project hello again")
            self.assertEqual("201", project_send["code"])
            bob_project = bob.recv_event("MESSAGE")
            self.assertEqual("project", bob_project["room"])
            self.assertEqual("project hello again", bob_project["text"])

            general_send = alice.request("SEND", room="general", text="general hello")
            self.assertEqual("201", general_send["code"])
            bob_general = bob.recv_event("MESSAGE")
            self.assertEqual("general", bob_general["room"])
            self.assertEqual("general hello", bob_general["text"])

            self.assertEqual("200", bob.request("LEAVE", room="project")["code"])
            self.assertEqual("403", bob.request("SEND", room="project", text="after leave")["code"])
            self.assertEqual("201", bob.request("SEND", room="general", text="still in general")["code"])
            self.assertEqual("409", bob.request("LEAVE", room="project")["code"])
            self.assertEqual("404", bob.request("LEAVE", room="missing")["code"])
        finally:
            alice.close()
            bob.close()

    def test_user_cannot_login_from_multiple_connections(self):
        alice = ProtoClient(self.port)
        duplicate = ProtoClient(self.port)
        try:
            self.assertEqual("201", alice.request("REGISTER", user="alice", password="pw1")["code"])
            self.assertEqual("201", alice.request("REGISTER", user="bob", password="pw2")["code"])
            self.assertEqual("200", alice.request("LOGIN", user="alice", password="pw1")["code"])

            self.assertEqual("409", duplicate.request("LOGIN", user="alice", password="pw1")["code"])
            self.assertEqual("409", alice.request("LOGIN", user="bob", password="pw2")["code"])

            alice.close()
            deadline = time.time() + 2
            while True:
                response = duplicate.request("LOGIN", user="alice", password="pw1")
                if response["code"] == "200":
                    break
                if time.time() >= deadline:
                    self.assertEqual("200", response["code"])
                time.sleep(0.05)
        finally:
            alice.close()
            duplicate.close()

    def test_logout_releases_user_without_closing_connection(self):
        client = ProtoClient(self.port)
        duplicate = ProtoClient(self.port)
        try:
            self.assertEqual("201", client.request("REGISTER", user="alice", password="pw1")["code"])
            self.assertEqual("201", client.request("REGISTER", user="bob", password="pw2")["code"])
            self.assertEqual("200", client.request("LOGIN", user="alice", password="pw1")["code"])
            self.assertEqual("409", duplicate.request("LOGIN", user="alice", password="pw1")["code"])

            logout = client.request("LOGOUT")
            self.assertEqual("200", logout["code"])
            self.assertEqual("alice", logout["user"])
            self.assertEqual("401", client.request("SEND", room="general", text="after logout")["code"])
            self.assertEqual("401", client.request("LOGOUT")["code"])

            self.assertEqual("200", duplicate.request("LOGIN", user="alice", password="pw1")["code"])
            self.assertEqual("409", client.request("LOGIN", user="alice", password="pw1")["code"])
            self.assertEqual("200", client.request("LOGIN", user="bob", password="pw2")["code"])
            self.assertEqual("201", client.request("SEND", room="general", text="bob is online")["code"])
        finally:
            client.close()
            duplicate.close()

    def test_client_send_uses_rest_of_line_as_text(self):
        bob = ProtoClient(self.port)
        script_path = None
        try:
            self.assertEqual("201", bob.request("REGISTER", user="bob", password="pw2")["code"])
            self.assertEqual("200", bob.request("LOGIN", user="bob", password="pw2")["code"])

            with tempfile.NamedTemporaryFile("w", delete=False) as script:
                script_path = script.name
                script.write("/register alice pw1\n")
                script.write("/login alice pw1\n")
                script.write("/send general rqwi wqeqwi qw q, wqeqw\n")
                script.write("/send general \"rqer, erqie\"\n")

            process = subprocess.Popen(
                [CLIENT, "--host", "127.0.0.1", "--port", str(self.port), "--script", script_path],
                cwd=ROOT,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
            )
            first = bob.recv_event("MESSAGE")
            second = bob.recv_event("MESSAGE")
            stdout, stderr = process.communicate(timeout=5)
            self.assertEqual(0, process.returncode, "stdout={}\nstderr={}".format(stdout, stderr))
            self.assertEqual("rqwi wqeqwi qw q, wqeqw", first["text"])
            self.assertEqual("\"rqer, erqie\"", second["text"])
        finally:
            bob.close()
            if script_path is not None:
                os.unlink(script_path)


if __name__ == "__main__":
    unittest.main()
