"""本地 OpenAI 兼容 mock：验证 CapChat 的请求构造、SSE 流式解析与解码，不花钱。

故意做的几件"坏"事，对应固件里最容易出错的几个点：
  1. 中文一律 \\uXXXX —— 压 unescape
  2. 流式用 Transfer-Encoding: chunked —— 不解码就会把 "1a3\\r\\n" 混进 JSON
  3. 有一帧故意从中间劈成两个 chunk —— 一行 SSE 跨 TCP 包
  4. 首帧 delta 只有 role、content 为空 —— 不能当成"空回复"
  5. Authorization 带 badkey 返回 401；正文带"错"返回流内 error
  6. 正文带"慢"时每段间隔 400ms —— 用来测中断
"""
import http.server
import json
import os
import sys
import time

LOG = os.path.join(os.environ.get("TEMP", "."), "last_req.json")
PORT = int(sys.argv[1]) if len(sys.argv) > 1 else 8088

REPLY_LONG = (
    "收到！第一行：中文折行测试，这行会一直写到屏幕右边缘，看它会不会刚好在"
    "边界处换行而不是溢出。\n第二行带\"引号\"和反斜杠\\符号，还有\t制表符。\n"
    "第三行结束。"
)
REPLY_SHORT = "好的，这是短回复。"
REPLY_SLOW = "这是一段慢慢吐出来的话，专门用来测中断：按住任意键应该立刻停下。"


def pieces_of(text):
    """把回复切成若干 delta，模拟真实模型逐字吐字。"""
    out = []
    i = 0
    while i < len(text):
        n = 3 if (i // 3) % 2 else 1
        out.append(text[i:i + n])
        i += n
    return out


class H(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def do_POST(self):
        n = int(self.headers.get("Content-Length", 0) or 0)
        body = self.rfile.read(n)
        try:
            with open(LOG, "wb") as f:
                f.write(body)
        except OSError:
            pass

        raw = body.decode("utf-8", "replace")
        auth = self.headers.get("Authorization", "")

        if "badkey" in auth:
            self._json(401, {"error": {"message": "Authentication Fails (mock 401)",
                                       "type": "auth"}})
            return

        try:
            req = json.loads(raw)
        except Exception:
            req = {}
        if "错" in raw:
            self._json(400, {"error": {"message": "模型拒绝了这个请求 (mock 400)"}})
            return

        stream = bool(req.get("stream"))
        if "长" in raw:
            text = REPLY_LONG
        elif "慢" in raw:
            text = REPLY_SLOW
        else:
            text = REPLY_SHORT

        if stream:
            self._sse(text, slow="慢" in raw)
        else:
            self._json(200, {
                "id": "mock-1", "object": "chat.completion",
                "choices": [{"index": 0,
                             "message": {"role": "assistant", "content": text},
                             "finish_reason": "stop"}],
                "usage": {"prompt_tokens": 30, "completion_tokens": 40,
                          "total_tokens": 70},
            })

    # ── 非流式 ──────────────────────────────────────────
    def _json(self, code, payload):
        data = json.dumps(payload, ensure_ascii=True).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    # ── 流式（chunked）──────────────────────────────────
    def _sse(self, text, slow=False):
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream; charset=utf-8")
        self.send_header("Cache-Control", "no-cache")
        self.send_header("Transfer-Encoding", "chunked")
        self.end_headers()

        def chunk(data: bytes):
            self.wfile.write(("%x\r\n" % len(data)).encode() + data + b"\r\n")
            self.wfile.flush()

        def frame(delta=None, role=None, finish=None):
            d = {}
            if role:
                d["role"] = role
            if delta is not None:
                d["content"] = delta
            obj = {
                "id": "mock-1", "object": "chat.completion.chunk",
                "model": "mock",
                "choices": [{"index": 0, "delta": d, "finish_reason": finish}],
            }
            return ("data: " + json.dumps(obj, ensure_ascii=True) + "\n\n").encode()

        # 首帧：只有 role，content 为空 —— 固件不能当"空回复"收工
        chunk(frame(delta="", role="assistant"))

        ps = pieces_of(text)
        for i, p in enumerate(ps):
            f = frame(delta=p)
            # 第 3 帧故意从中间劈开，模拟一行 SSE 跨两个 TCP 包
            if i == 2 and len(f) > 8:
                h = len(f) // 2
                chunk(f[:h])
                time.sleep(0.02)
                chunk(f[h:])
            else:
                chunk(f)
            time.sleep(0.4 if slow else 0.02)

        chunk(frame(finish="stop"))
        chunk(b"data: [DONE]\n\n")
        chunk(b"")          # 结束块

    def log_message(self, *a):
        pass


if __name__ == "__main__":
    with http.server.ThreadingHTTPServer(("0.0.0.0", PORT), H) as srv:
        print(f"mock listening on 0.0.0.0:{PORT}", flush=True)
        srv.serve_forever()
