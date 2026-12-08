#!/usr/bin/env python3
"""local_model_server.py: a GGUF model behind OpenAI chat completions,
with tool calls, the way llama.cpp's `llama-server --jinja` serves one
(the inference page's phone setup), for testing NEos's agent on a PC.

The prompt is the model's own chat template (from the GGUF), with the
tools and the tool results in it; <tool_call>{...}</tool_call> in the
output (Qwen/Hermes form) becomes OpenAI tool_calls.

    pip install llama-cpp-python
    python3 tools/relay/local_model_server.py --model qwen2.5-1.5b-instruct-q4_k_m.gguf --port 9931
"""
import argparse, json, re, time
from http.server import BaseHTTPRequestHandler, HTTPServer

import jinja2
from jinja2.sandbox import ImmutableSandboxedEnvironment
from llama_cpp import Llama

ap = argparse.ArgumentParser()
ap.add_argument("--model", required=True)
ap.add_argument("--port", type=int, default=9931)
ap.add_argument("--ctx", type=int, default=8192)
ap.add_argument("--threads", type=int, default=4)
ap.add_argument("--max-tokens", type=int, default=512, help="cap per answer")
args = ap.parse_args()

llm = Llama(model_path=args.model, n_ctx=args.ctx, n_threads=args.threads, verbose=False)
tmpl_text = llm.metadata.get("tokenizer.chat_template")
if not tmpl_text:
    raise SystemExit("the model has no chat template")
env = ImmutableSandboxedEnvironment(trim_blocks=True, lstrip_blocks=True)
env.globals["raise_exception"] = lambda m: (_ for _ in ()).throw(jinja2.TemplateError(m))
template = env.from_string(tmpl_text)
CALL = re.compile(r"<tool_call>\s*(\{.*?\})\s*</tool_call>", re.S)
n_calls = [0]


def prompt_for(req):
    msgs = []
    for m in req.get("messages", []):
        m = dict(m)
        if m.get("tool_calls"):
            calls = []
            for c in m["tool_calls"]:
                f = dict(c.get("function", {}))
                if isinstance(f.get("arguments"), str):
                    try:
                        f["arguments"] = json.loads(f["arguments"])
                    except ValueError:
                        pass
                calls.append({**c, "function": f})
            m["tool_calls"] = calls
        if m.get("content") is None:
            m["content"] = ""
        msgs.append(m)
    return template.render(messages=msgs, tools=req.get("tools") or None, add_generation_prompt=True)


def complete(req):
    text = prompt_for(req)
    out = llm.create_completion(text, max_tokens=min(int(req.get("max_tokens") or 512), args.max_tokens),
                                temperature=0.2, stop=["<|im_end|>", "<|endoftext|>"])
    gen = out["choices"][0]["text"]
    calls = []
    for m in CALL.finditer(gen):
        try:
            c = json.loads(m.group(1))
        except ValueError:
            continue
        n_calls[0] += 1
        calls.append({"id": f"call_{n_calls[0]}", "type": "function",
                      "function": {"name": c.get("name", ""), "arguments": json.dumps(c.get("arguments", {}))}})
    content = CALL.sub("", gen).strip()
    msg = {"role": "assistant", "content": content or None}
    if calls:
        msg["tool_calls"] = calls
    fin = "tool_calls" if calls else ("length" if out["choices"][0].get("finish_reason") == "length" else "stop")
    return {"id": f"chatcmpl-{int(time.time() * 1000)}", "object": "chat.completion", "model": "local",
            "choices": [{"index": 0, "message": msg, "finish_reason": fin}], "usage": out.get("usage", {})}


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
            self.answer(200, {"object": "list", "data": [{"id": "local", "object": "model"}]})
        else:
            self.answer(404, {"error": {"message": "not found"}})

    def do_POST(self):
        raw = self.rfile.read(int(self.headers.get("content-length", 0)))
        if self.path != "/v1/chat/completions":
            self.answer(404, {"error": {"message": "not found"}})
            return
        try:
            req = json.loads(raw)
        except ValueError as e:
            self.answer(400, {"error": {"message": f"not JSON: {e}"}})
            return
        t = time.time()
        try:
            res = complete(req)
        except Exception as e:
            self.answer(500, {"error": {"message": f"{type(e).__name__}: {e}"}})
            return
        m = res["choices"][0]["message"]
        print(f"[model] {len(req.get('messages', []))} messages -> "
              f"{[c['function']['name'] + ' ' + c['function']['arguments'] for c in m.get('tool_calls', [])] or repr((m['content'] or '')[:80])}"
              f" ({time.time() - t:.1f} s)", flush=True)
        self.answer(200, res)


print(f"[model] {args.model} on 127.0.0.1:{args.port}", flush=True)
HTTPServer(("127.0.0.1", args.port), H).serve_forever()
