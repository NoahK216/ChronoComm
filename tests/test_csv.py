"""Read actual C++ reporter output with the standard CSV reader."""
import csv
import io
from pathlib import Path
import subprocess
import unittest


class CSVTests(unittest.TestCase):
    def test_summary_pools_raw_samples(self):
        binary = Path(__file__).resolve().parents[1] / "test_csv"
        output = subprocess.check_output([str(binary), "star", "pool"],
                                         universal_newlines=True)
        rows = [line.split() for line in output.splitlines() if line.startswith("idx")]
        self.assertEqual(len(rows), 4)
        for event, index, median, std, count in rows:
            self.assertEqual(float(median), 10.5 + int(index))
            self.assertAlmostEqual(float(std), 38.17678177461619, places=3)
            self.assertEqual(int(count), 6)

    def test_reporting(self):
        binary = Path(__file__).resolve().parents[1] / "test_csv"
        header = ("mode,connections,window,size_bytes,connection_id,sender_rank,"
                  "receiver_rank,sender_node,receiver_node,event,index,median_us,std_us,samples")
        value = 1.2345678901234567
        for arg, mode, connections in (("pair", "one-to-one", 1),
                                        ("star", "one-to-many", 2),
                                        ("graph", "graph", 2)):
            with self.subTest(mode=mode):
                output = subprocess.check_output([str(binary), arg],
                                                 universal_newlines=True)
                self.assertEqual(output.count(header), 1)
                self.assertNotIn("#", output)
                rows = list(csv.DictReader(io.StringIO(output)))
                self.assertTrue(all(set(r) == set(header.split(",")) for r in rows))
                measurements = [r for r in rows if r["event"] != "node"]
                self.assertEqual(len(measurements), 2 * connections * 4)
                for size in (64, 128):
                    block = [r for r in measurements if int(r["size_bytes"]) == size]
                    for cid in range(connections):
                        events = [r for r in block if int(r["connection_id"]) == cid]
                        self.assertEqual([r["event"] for r in events],
                                         ["clock_offset", "all_posted", "idx", "idx"])
                        self.assertEqual([r["index"] for r in events], ["", "", "0", "1"])
                        self.assertEqual([float(r["median_us"]) for r in events],
                                         [-value, value, value + cid, value + cid + 1])
                        for row in events:
                            self.assertEqual(row["mode"], mode)
                            self.assertEqual(int(row["connections"]), connections)
                            self.assertEqual(int(row["window"]), 2)
                            self.assertEqual(row["sender_rank"], "0")
                            self.assertEqual(int(row["receiver_rank"]), cid + 1)
                            self.assertEqual(row["sender_node"], 'sender,quoted"host')
                            self.assertEqual(row["receiver_node"], "receiver\nline" if cid == 0 else "receiver2")
                            self.assertEqual(float(row["std_us"]), 0)
                            self.assertEqual(int(row["samples"]), 2)
                nodes = [r for r in rows if r["event"] == "node"]
                self.assertEqual(len(nodes), 2 if mode == "graph" else 0)
                for row in nodes:
                    self.assertEqual(row["sender_rank"], "3")
                    self.assertEqual(row["sender_node"], "isolated")
                    for field in ("connection_id", "receiver_rank", "receiver_node",
                                  "index", "median_us", "std_us", "samples"):
                        self.assertEqual(row[field], "")


if __name__ == "__main__":
    unittest.main()
