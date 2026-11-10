"""Local Flight Review host and structured evidence API for the QGC desktop app."""

from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
import contextlib
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import runpy
import signal
import socket
import sys
import uuid


def configure_upstream(upstream_root, storage_directory):
    app = Path(upstream_root).resolve()/"app"
    if not (app/"plot_app"/"main.py").is_file():
        raise RuntimeError("Flight Review source is missing. Run git submodule update --init --recursive flight_review")
    sys.path[:0] = [str(app), str(app/"plot_app")]
    # Explicit source loading also preserves config.py's relative file lookups
    # in a frozen Windows build, where normal imports otherwise live in _internal.
    config_spec = importlib.util.spec_from_file_location("config", app/"plot_app"/"config.py")
    config = importlib.util.module_from_spec(config_spec)
    sys.modules["config"] = config
    config_spec.loader.exec_module(config)
    storage = Path(storage_directory).resolve()
    # The pinned upstream does not expose an environment override. Keep writes in
    # user data so a packaged application also works under read-only Program Files.
    paths = {"__STORAGE_PATH": storage, "__LOG_FILE_PATH": storage/"log_files",
             "__DB_FILENAME": storage/"logs.sqlite", "__CACHE_FILE_PATH": storage/"cache",
             "__AIRFRAMES_FILENAME": storage/"cache"/"airframes.xml",
             "__PARAMETERS_FILENAME": storage/"cache"/"parameters.xml",
             "__EVENTS_FILENAME": storage/"cache"/"events.json.xz",
             "__RELEASES_FILENAME": storage/"cache"/"releases.json"}
    for name, path in paths.items():
        setattr(config, name, str(path))
    config.__DB_FILENAME_CUSTOM = ""
    sys.modules["plot_app.config"] = config
    import helper
    if not hasattr(signal, "SIGALRM"):
        helper._log_load_timeout = lambda _seconds, _file_name: contextlib.nullcontext()
    # Plot metadata is optional. Use bundled/cached definitions; no background
    # network fetches during a local diagnosis or chart render.
    helper.download_file_maybe = lambda filename, _url: 1 if Path(filename).is_file() else 0
    socket.setdefaulttimeout(10)
    runpy.run_path(str(app/"setup_db.py"), run_name="__qgc_setup_db__")
    return app, storage


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--flight-review-root", required=True)
    parser.add_argument("--storage-dir", required=True)
    parser.add_argument("--port", type=int, default=0)
    args = parser.parse_args()
    app, storage = configure_upstream(args.flight_review_root, args.storage_dir)

    from bokeh.application import Application
    from bokeh.application.handlers import DirectoryHandler
    from bokeh.server.server import Server
    from tornado import ioloop, web
    from pyulog import ULog
    from pyulog.px4_events import PX4Events
    from analysis import build_analysis, render_charts
    from helper import get_log_filename, validate_log_id
    from tornado_handlers.download import DownloadHandler
    from tornado_handlers.three_d import ThreeDHandler

    pool = ThreadPoolExecutor(max_workers=1)
    results_directory = storage/"analysis"
    results_directory.mkdir(parents=True, exist_ok=True)

    def analyze(body, session, log_id, original_name):
        path = Path(get_log_filename(log_id))
        path.write_bytes(body)
        # Parse the data, not Bokeh HTML or rendered pixels. The standard plot
        # loader filters out landed-state topics required by the evidence export.
        ulog = ULog(str(path), disable_str_exceptions=True)
        if not ulog.data_list:
            raise ValueError("ULog contains no data samples")
        event_error, decoded = "", []
        try:
            decoder = PX4Events()
            decoder.set_default_json_definitions_cb(lambda _already_loaded: None)
            decoded = decoder.get_logged_events(ulog)
            if any(d.name == "event" for d in ulog.data_list) and (not decoded or any("Unknown event with ID" in item[2] for item in decoded)):
                event_error = "事件定义不完整，部分 event 尚未解码；保留原始日志供查看。"
        except Exception as error:
            event_error = str(error)
        report, plot_data = build_analysis(ulog, session, decoded, event_error)
        report["source"] = {"originalFileName": original_name, "sha256": hashlib.sha256(body).hexdigest(),
                            "logId": log_id, "parser": "pyulog", "integration": "qgc-flight-review-adapter"}
        out = results_directory/log_id
        out.mkdir(exist_ok=True)
        try:
            report["charts"] = render_charts(plot_data, out)
        except Exception as error:
            report["charts"] = []
            report["dataQuality"]["chartError"] = str(error)
        for chart in report["charts"]:
            chart["url"] = f"/analysis/{log_id}/{chart['file']}"
        report["flightReview"] = {"plotUrl": f"/plot_app?log={log_id}",
                                  "analysisUrl": f"/analysis/{log_id}/analysis.json"}
        temporary = out/"analysis.json.tmp"
        temporary.write_text(json.dumps(report, ensure_ascii=False, allow_nan=False, indent=2), encoding="utf-8")
        temporary.replace(out/"analysis.json")
        return report

    class LocalHandler(web.RequestHandler):
        def prepare(self):
            # No CORS, and do not accept cross-origin browser submissions.
            if self.request.headers.get("Origin"):
                raise web.HTTPError(403, "Browser-origin API submissions are disabled")

        def set_default_headers(self):
            self.set_header("Cache-Control", "no-store")
            self.set_header("X-Content-Type-Options", "nosniff")

    class HealthHandler(LocalHandler):
        def get(self):
            self.write({"service": "qgc-flight-review", "apiVersion": 1})

    class AnalyzeHandler(LocalHandler):
        async def post(self):
            files = self.request.files.get("filearg", [])
            if len(files) != 1 or not files[0]["filename"].lower().endswith(".ulg"):
                raise web.HTTPError(400, "Exactly one .ulg file is required")
            try:
                session = json.loads(self.get_body_argument("session", "{}"))
                if not isinstance(session, dict):
                    raise ValueError("session must be an object")
            except (ValueError, TypeError) as error:
                raise web.HTTPError(400, str(error)) from error
            log_id = str(uuid.uuid4())
            try:
                report = await ioloop.IOLoop.current().run_in_executor(
                    pool, analyze, files[0]["body"], session, log_id, files[0]["filename"])
            except Exception as error:
                self.set_status(422)
                self.write({"error": str(error)})
                return
            self.set_header("Content-Type", "application/json; charset=utf-8")
            self.finish(json.dumps(report, ensure_ascii=False, allow_nan=False))

    class ValidatedStaticHandler(web.StaticFileHandler):
        def validate_absolute_path(self, root, absolute_path):
            relative = Path(absolute_path).relative_to(Path(root))
            if len(relative.parts) != 2 or not validate_log_id(relative.parts[0]):
                raise web.HTTPError(404)
            return super().validate_absolute_path(root, absolute_path)

    patterns = [(r"/api/v1/health", HealthHandler), (r"/api/v1/analyze", AnalyzeHandler),
                (r"/download", DownloadHandler), (r"/3d", ThreeDHandler),
                (r"/analysis/(.*)", ValidatedStaticHandler, {"path": str(results_directory)}),
                (r"/", web.RedirectHandler, {"url": "/api/v1/health"})]
    applications = {"/plot_app": Application(DirectoryHandler(filename=str(app/"plot_app")))}
    server = Server(applications, extra_patterns=patterns, port=args.port, address="127.0.0.1",
                    num_procs=1, http_server_kwargs={"max_buffer_size": 256*1024*1024},
                    websocket_max_message_size=100*1024*1024)
    server.start()
    print("QGC_FLIGHT_REVIEW_READY="+json.dumps({"url": f"http://127.0.0.1:{server.port}",
                                               "apiVersion": 1}), flush=True)
    try:
        server.io_loop.start()
    finally:
        server.stop()
        pool.shutdown(wait=False, cancel_futures=True)


if __name__ == "__main__":
    main()
