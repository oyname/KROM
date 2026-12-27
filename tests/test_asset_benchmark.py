from pathlib import Path
import sys
import unittest
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"tools"))
import asset_benchmark as benchmark


class Report(unittest.TestCase):
    def test_summary(self):
        runs = [dict(cache="cold",loadMs=[100,20,30],frameMs=list(range(1,101)),readMs=[5,7]),
                dict(cache="warm",loadMs=[25,5,9],frameMs=[6],readMs=[])]
        summary = benchmark.summarize(runs)
        self.assertEqual(summary["cold"]["firstFrameMs"]["median"],100)
        self.assertEqual(summary["cold"]["switchMs"]["median"],25)
        self.assertEqual(summary["cold"]["frameMs"]["p95"],95)
        self.assertEqual(summary["warm"]["switchMs"]["count"],2)
        self.assertIsNone(summary["warm"]["readMs"])
        self.assertIsNone(summary["warm"]["sampledLocalVideoBytes"])


if __name__ == "__main__":
    unittest.main()
