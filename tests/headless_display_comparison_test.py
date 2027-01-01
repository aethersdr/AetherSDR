import copy
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from compare_headless_display import compare, summarize


class Comparison(unittest.TestCase):
    def setUp(self):
        self.records = []
        for n in range(1, 5):
            feed = dict(count=125, nonflat=100, invalid=0, state="active", gapMs=43,
                        min=-120, max=-90, packets=250*n, bytes=1000*n, errors=0, late=0, reordered=0)
            self.records.append(dict(ageMs=5000*n, ms=5000, trafficMs=5000*n, trafficCurrent=True,
                                     pan=1, fps=25, waterfallRate=80, bins=1024, samples=2460,
                                     x=1024, y=700, final=False, fft=feed, rows=feed.copy()))

    def test_complete(self):
        result = summarize(self.records, 15)
        self.assertEqual(result["fft"]["hz"], 25)
        self.assertEqual(result["rows"]["bytesPerSecond"], 200)
        self.assertEqual(compare(result, result)["fft"], 1)
        with self.assertRaises(ValueError):
            compare(result, dict(result, rates=(10, 80)))

    def test_invalid_windows(self):
        for edit in (lambda r: r.pop(1), lambda r: r[2]["fft"].update(bytes=0),
                     lambda r: r[1].update(trafficCurrent=False), lambda r: r[1].update(pan=2),
                     lambda r: r[1]["rows"].update(invalid=1), lambda r: r[1].update(fps=20)):
            records = copy.deepcopy(self.records)
            edit(records)
            with self.assertRaises(ValueError):
                summarize(records, 10)


if __name__ == "__main__":
    unittest.main()
