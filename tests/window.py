"""Drive the real client using Wayland wire events on a private socket pair."""
import os
import socket
import struct
import subprocess
import time


def words(*values):
    return struct.pack(f"={len(values)}I", *values)


def decode(data):
    return struct.unpack(f"={len(data) // 4}I", data)


def string(name):
    data = name.encode() + b"\0"
    return words(len(data)) + data + bytes(-len(data) % 4)


class Display:
    globals = [
        ("wl_compositor", 4),
        ("wl_shm", 1),
        ("xdg_wm_base", 1),
        ("wp_viewporter", 1),
        ("wp_fractional_scale_manager_v1", 1),
        ("wl_seat", 4),
    ]

    def __init__(self, connection, extensions):
        self.extensions = extensions is True
        self.overlay = None
        self.shaped = False
        self.modes = []
        if extensions == "ext":
            self.globals = self.globals + [("ext_foreign_toplevel_list_v1", 1)]
        if self.extensions:
            self.globals = self.globals + [
                ("wp_cursor_shape_manager_v1", 1),
                ("zxdg_decoration_manager_v1", 1),
                ("zwlr_layer_shell_v1", 1),
                ("zwlr_foreign_toplevel_manager_v1", 1),
                ("ext_foreign_toplevel_list_v1", 1),
            ]
        self.connection = connection
        self.objects = {1: "display"}
        self.fds = []
        self.pools = {}
        self.buffers = {}
        self.surface = self.attached = None
        self.app_id = self.ack = self.resized = self.done = False
        self.destination = None
        self.maximized = None
        self.restored = False
        self.terminate = None
        self.frames = 0
        self.stage = 0

    def event(self, obj, opcode, body=b""):
        self.connection.sendmsg([words(obj, ((8 + len(body)) << 16) | opcode) + body])

    def configure(self, w, h, *states):
        self.ack = False
        self.event(self.top, 0, words(w, h, 4 * len(states), *states))
        self.event(self.shell, 0, words(22 + self.frames))

    def click(self, x, y):
        self.event(self.mouse, 0, words(32, self.surface, x * 256, y * 256))
        self.event(self.mouse, 3, words(33, 33, 272, 1))
        self.event(self.mouse, 3, words(34, 34, 272, 0))

    def commit(self):
        if not self.attached:
            if self.overlay:
                self.event(self.overlay, 0, words(75, 420, 248))
            else:
                self.configure(1080, 728)
            return
        fd, width, height = self.buffers[self.attached]
        assert self.app_id
        assert self.destination == (width * 4 // 5, height * 4 // 5)
        assert len(os.pread(fd, 4, 0)) == 4
        self.event(self.attached, 0)  # release
        self.attached = None
        self.frames += 1
        if self.stage == 0:
            assert self.ack and (width, height) == (1350, 910)
            self.event(self.mouse, 0, words(1, self.surface, 175 * 256, 26 * 256))
            self.event(self.mouse, 3, words(2, 2, 272, 1))
            self.event(self.mouse, 3, words(3, 3, 272, 0))
            self.configure(800, 560)
            self.stage = 1
        elif self.stage == 1 and self.ack:
            assert (width, height) == (1000, 700)
            self.event(self.keyboard, 3, words(4, 4, 106, 1))  # Right
            self.event(self.keyboard, 3, words(5, 5, 106, 0))
            self.event(self.keyboard, 3, words(6, 6, 63, 1))  # F5
            self.event(self.keyboard, 3, words(7, 7, 63, 0))
            self.stage = 2
        elif self.stage == 2:
            # The memory row is tinted after navigating from CPU to memory.
            x, y = 95, 151
            pixel = os.pread(fd, 4, 4 * (int(y * 1.25) * width + int(x * 1.25)))
            if pixel[0] > 78:
                self.stage = 3
        elif self.stage == 3 and not self.restored:
            # Maximize, then leave the size to the client. It restores its own.
            if self.maximized is None:
                self.maximized = False
                self.configure(1600, 1000, 1)
            elif not self.maximized and (width, height) == (2000, 1250):
                self.maximized = True
                self.configure(0, 0)
            elif self.maximized and self.ack:
                assert (width, height) == (1000, 700)
                self.restored = True
                self.event(self.mouse, 2, words(8, 500 * 256, 20 * 256))
        elif self.stage == 3 and self.extensions:
            assert self.shaped
            assert self.modes == [2]  # Ask the compositor for its decorations
            self.click(764, 28)
            self.stage = 4
        elif self.stage == 4:
            self.click(300, 411)  # Show the built-in buttons
            self.stage = 4.5
        elif self.stage == 4.5 and self.modes == [2, 1]:
            self.click(344, 495)
            self.stage = 5
        elif self.stage == 5 and self.overlay:
            assert (width, height) == (525, 310)
            self.click(250, 20)
            self.stage = 6
        elif self.stage == 6 and not self.overlay:
            self.event(self.top, 1)
            self.done = True
        elif self.stage == 3:
            if self.terminate:
                self.terminate()
            else:
                self.event(self.top, 1)
            self.done = True

    def request(self, obj, opcode, body):
        args = decode(body)
        kind = self.objects[obj]
        if kind == "display" and opcode == 1:
            registry = args[0]
            self.objects[registry] = "registry"
            for i, (name, version) in enumerate(self.globals):
                self.event(registry, 0, words(i + 1) + string(name) + words(version))
        elif kind == "display" and opcode == 0:
            self.event(args[0], 0, words(1))
            self.event(1, 1, words(args[0]))
        elif kind == "registry":
            name, version = self.globals[args[0] - 1]
            new = args[-1]
            self.objects[new] = name
            if name == "zwlr_foreign_toplevel_manager_v1":
                foreign = 0xff000000
                self.event(new, 0, words(foreign))
                self.event(foreign, 0, string("Task manager"))
                self.event(foreign, 1, string("soluk"))
                self.event(foreign, 4, words(4, 2))
                self.event(foreign, 5)
            if name == "ext_foreign_toplevel_list_v1" and not self.extensions:
                for i in range(2):
                    handle = 0xff000000 + i
                    self.objects[handle] = "ext_handle"
                    self.event(new, 0, words(handle))
                    self.event(handle, 4, string("window-" + str(i)))
                    self.event(handle, 3, string("soluk"))
                    self.event(handle, 2, string("Same title"))
                    self.event(handle, 1)
                self.event(handle, 3, string("org.example.Other"))
                self.event(handle, 1)
                self.event(handle, 0)
            if name == "wl_seat":
                self.event(new, 0, words(3))
            if name == "wl_shm":
                for fmt in [0, 1]:
                    self.event(new, 0, words(fmt))
        elif kind == "ext_foreign_toplevel_list_v1" and opcode == 0:
            self.event(obj, 1)
        elif kind == "wp_cursor_shape_manager_v1":
            self.objects[args[0]] = "shape"
        elif kind == "zxdg_decoration_manager_v1" and opcode == 1:
            self.objects[args[0]] = "decoration"
        elif kind == "decoration" and opcode == 1:
            self.modes.append(args[0])
        elif kind == "shape":
            self.shaped = True
        elif kind == "zwlr_layer_shell_v1":
            self.overlay, self.surface = args[:2]
            self.objects[self.overlay] = "overlay"
        elif kind == "overlay" and opcode == 7:
            self.overlay = None
        elif kind == "wl_seat":
            if opcode == 0:
                self.mouse = args[0]
                self.objects[self.mouse] = "pointer"
            if opcode == 1:
                self.keyboard = args[0]
                self.objects[self.keyboard] = "keyboard"
                self.event(self.keyboard, 5, words(30, 400))
        elif kind == "wl_compositor":
            self.objects[args[0]] = "surface"
        elif kind == "wp_viewporter":
            self.objects[args[0]] = "viewport"
        elif kind == "viewport" and opcode == 2:
            self.destination = args
        elif kind == "wp_fractional_scale_manager_v1":
            self.objects[args[0]] = "scale"
            self.event(args[0], 0, words(150))
        elif kind == "xdg_wm_base" and opcode == 2:
            self.shell, self.surface = args
            self.objects[self.shell] = "shell"
        elif kind == "shell" and opcode == 1:
            self.top = args[0]
            self.objects[self.top] = "top"
        elif kind == "shell" and opcode == 4:
            self.ack = True
        elif kind == "top" and opcode == 3:
            self.app_id = b"soluk" in body
        elif kind == "wl_shm":
            self.objects[args[0]] = "pool"
            self.pools[args[0]] = self.fds.pop(0)
        elif kind == "pool" and opcode == 0:
            self.objects[args[0]] = "buffer"
            self.buffers[args[0]] = (self.pools[obj], args[2], args[3])
        elif kind == "pool" and opcode == 1 or kind == "buffer" and opcode == 0:
            self.event(1, 1, words(obj))
        elif obj == self.surface:
            if opcode == 1:
                self.attached = args[0]
            if opcode == 6:
                self.commit()

    def run(self):
        deadline = time.monotonic() + 10
        pending = b""
        while not self.done:
            assert time.monotonic() < deadline, f"timeout at stage {self.stage}"
            data, ancillary, _, _ = self.connection.recvmsg(65536, 8192)
            assert data
            for level, kind, fds in ancillary:
                if level == socket.SOL_SOCKET and kind == socket.SCM_RIGHTS:
                    self.fds.extend(decode(fds))
            pending += data
            while len(pending) >= 8:
                obj, head = decode(pending[:8])
                size = head >> 16
                if len(pending) < size:
                    break
                self.request(obj, head & 65535, pending[8:size])
                pending = pending[size:]


for extensions in (False, "ext", True):
    server, client = socket.socketpair()
    server.settimeout(5)
    env = dict(os.environ, WAYLAND_SOCKET=str(client.fileno()))
    with subprocess.Popen(["build/soluk"], env=env, pass_fds=[client.fileno()]) as process:
        client.close()
        try:
            display = Display(server, extensions)
            if extensions == "ext":
                display.terminate = process.terminate  # A clean exit on SIGTERM
            display.run()
            assert process.wait(timeout=5) == 0
        finally:
            if process.poll() is None:
                process.terminate()
print("OK · xdg-shell · ext/wlr windows · 125% scale · resize · restore · SIGTERM · pointer · keyboard · layer-shell · close")
