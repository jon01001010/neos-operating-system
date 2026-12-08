#!/usr/bin/env python3
"""mock_model.py: a stand-in for a model server, for testing NEos's agent
without a model. Answers the way llama.cpp's server does (OpenAI chat
completions, /v1/chat/completions) and the way the Claude API does
(/v1/messages), from a script: the first answer of a turn asks to run a
terminal line, the next one reports what came back.

Every request body is checked as JSON and kept in build/mock_requests/.

    python3 tools/relay/mock_model.py --port 9931 --line help
"""
import argparse, json, os
from http.server import BaseHTTPRequestHandler, HTTPServer

ap = argparse.ArgumentParser()
ap.add_argument("--port", type=int, default=9931)
ap.add_argument("--line", default="help", help="the terminal line the model asks for")
args = ap.parse_args()

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
KEEP = os.path.join(ROOT, "build", "mock_requests")
os.makedirs(KEEP, exist_ok=True)
count = [0]


def summary(out):
    lines = [l for l in out.split("\n") if l.strip()]
    first = lines[1] if len(lines) > 1 else (lines[0] if lines else "")
    return f"I ran '{args.line}'; the terminal printed {len(lines)} lines, the first: {first.strip()}"


class H(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *a):
        pass

    def answer(self, code, obj):
        body = json.dumps(obj).encode()
        self.send_response(code)
        self.send_header("content-type", "application/json")
        self.send_header("content-length", str(len(body)))
        self.send_header("connection", "close")
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        if self.path == "/v1/models":
            self.answer(200, {"object": "list", "data": [{"id": "mock", "object": "model"}]})
        else:
            self.answer(404, {"error": {"message": "not found"}})

    def do_POST(self):
        raw = self.rfile.read(int(self.headers.get("content-length", 0)))
        count[0] += 1
        with open(os.path.join(KEEP, f"{count[0]:02d}{self.path.replace('/', '_')}.json"), "wb") as f:
            f.write(raw)
        try:
            req = json.loads(raw)
        except ValueError as e:
            print(f"[mock] request {count[0]}: NOT JSON: {e}", flush=True)
            self.answer(400, {"error": {"message": f"not JSON: {e}"}})
            return
        msgs = req.get("messages", [])
        print(f"[mock] request {count[0]} {self.path}: {len(msgs)} messages, tools: "
              f"{[t.get('name') or t.get('function', {}).get('name') for t in req.get('tools', [])]}", flush=True)
        last = msgs[-1] if msgs else {}
        if self.path == "/v1/chat/completions":
            if last.get("role") == "tool":
                msg = {"role": "assistant", "content": summary(last.get("content", ""))}
                fin = "stop"
            else:
                msg = {"role": "assistant", "content": None, "tool_calls": [{
                    "id": f"call_{count[0]}", "type": "function",
                    "function": {"name": "terminal", "arguments": json.dumps({"line": args.line})}}]}
                fin = "tool_calls"
            self.answer(200, {"id": f"chatcmpl-{count[0]}", "object": "chat.completion", "model": "mock",
                              "choices": [{"index": 0, "message": msg, "finish_reason": fin}]})
        elif self.path == "/v1/messages":
            c = last.get("content")
            if isinstance(c, list) and c and c[0].get("type") == "tool_result":
                content = [{"type": "text", "text": summary(c[0].get("content", ""))}]
                stop = "end_turn"
            else:
                content = [{"type": "thinking", "thinking": "", "signature": "mock-signature"},
                           {"type": "tool_use", "id": f"toolu_{count[0]}", "name": "terminal", "input": {"line": args.line}}]
                stop = "tool_use"
            self.answer(200, {"id": f"msg_{count[0]}", "type": "message", "role": "assistant", "model": req.get("model"),
                              "content": content, "stop_reason": stop})
        else:
            self.answer(404, {"error": {"message": "not found"}})


print(f"[mock] model server on 127.0.0.1:{args.port}", flush=True)
HTTPServer(("127.0.0.1", args.port), H).serve_forever()
