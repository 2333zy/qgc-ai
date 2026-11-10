import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import time
import unittest

import requests

from test_analysis import write_sample_ulog


class BackendTest(unittest.TestCase):
    def test_windows_local_upload_analysis_and_chart(self):
        service = Path(__file__).resolve().parents[1]
        repository = service.parents[1]
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory)
            bundle_path = os.environ.get("QGC_FLIGHT_REVIEW_TEST_BUNDLE")
            environment = dict(os.environ)
            if bundle_path:
                bundle = Path(bundle_path).resolve()
                command = [str(bundle/"FlightReviewBackend.exe")]
                upstream = bundle/"flight_review"
                environment["PATH"] = str(Path(os.environ.get("SYSTEMROOT", "C:/Windows"))/"System32")
                environment.pop("PYTHONHOME", None)
                environment.pop("PYTHONPATH", None)
            else:
                command, upstream = [sys.executable, str(service/"backend.py")], repository/"flight_review"
            process = subprocess.Popen(command + ["--flight-review-root", str(upstream),
                                                  "--storage-dir", str(output/"storage")],
                                       cwd=output, env=environment,
                                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                                       encoding="utf-8", errors="replace")
            ready, transcript = [], []
            def read_output():
                for line in process.stdout:
                    transcript.append(line)
                    if line.startswith("QGC_FLIGHT_REVIEW_READY="):
                        ready.append(json.loads(line.split("=", 1)[1]))
            reader = threading.Thread(target=read_output, daemon=True)
            reader.start()
            try:
                deadline = time.monotonic()+45
                while not ready and process.poll() is None and time.monotonic() < deadline:
                    time.sleep(0.1)
                self.assertTrue(ready, "".join(transcript))
                base = ready[0]["url"]
                self.assertEqual(requests.get(base+"/api/v1/health", timeout=5).json()["apiVersion"], 1)
                path = output/"test.ulg"
                write_sample_ulog(path)
                with path.open("rb") as log:
                    response = requests.post(base+"/api/v1/analyze", files={"filearg": ("test.ulg", log)},
                                             data={"session": json.dumps({"flightId": "test-flight"})}, timeout=45)
                self.assertEqual(response.status_code, 200, response.text+"".join(transcript))
                report = response.json()
                self.assertEqual(report["flightId"], "test-flight")
                self.assertEqual(report["metrics"]["batteries"][0]["voltage_v"]["min"], 14)
                saved = requests.get(base+report["flightReview"]["analysisUrl"], timeout=5).json()
                self.assertEqual(saved["source"]["sha256"], report["source"]["sha256"])
                chart = requests.get(base+report["charts"][0]["url"], timeout=5)
                self.assertTrue(chart.content.startswith(b"\x89PNG"), chart.text[:100])
                bad = requests.post(base+"/api/v1/analyze", files={"filearg": ("bad.ulg", b"not a ULog")}, timeout=5)
                self.assertEqual(bad.status_code, 422)
                cross_origin = requests.post(base+"/api/v1/analyze", headers={"Origin": "https://example.com"}, timeout=5)
                self.assertEqual(cross_origin.status_code, 403)
            finally:
                process.terminate()
                process.wait(timeout=15)
                reader.join(timeout=2)
                process.stdout.close()


if __name__ == "__main__":
    unittest.main()
