import importlib.util
import io
import sqlite3
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

SCRIPT = Path(__file__).resolve().parents[2] / "simulator/scripts/import_playback_sqlite.py"
SPEC = importlib.util.spec_from_file_location("import_columns", SCRIPT)
importer = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(importer)
NETWORK = ('<network><attributes><attribute name="coordinateReferenceSystem">EPSG:3857</attribute></attributes>'
           '<nodes><node id="a" x="001.25" y="20.5" z="7.25"/><node id="b" lon="16.25" lat="59.75"/></nodes>'
           '<links><link id="a" from="a" to="b" length="100" freespeed="1.0e1"/></links></network>')


class NetworkColumnTests(unittest.TestCase):
    def load(self, xml=NETWORK, source_crs=None):
        connection = sqlite3.connect(":memory:")
        self.addCleanup(connection.close)
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / "network.xml"
            source.write_text(xml, encoding="utf-8")
            importer.create_schema(connection)
            self.assertEqual(importer.import_network(connection, source, source_crs), (2, 1))
        return connection

    def test_original_columns_with_replaced_ecef_coordinates(self):
        db = self.load()
        self.assertEqual({r[1] for r in db.execute("PRAGMA table_info(nodes)")},
                         {"id", "x", "y", "z", "lon", "lat"})
        self.assertEqual({r[1] for r in db.execute("PRAGMA table_info(links)")},
                         {"id", "from", "to", "length", "freespeed"})
        point = tuple(map(float, db.execute("SELECT x,y,z FROM nodes WHERE id='a'").fetchone()))
        expected = importer.Transformer.from_crs("EPSG:3857", "EPSG:4978", always_xy=True).transform(1.25, 20.5, 7.25)
        for actual, wanted in zip(point, expected):
            self.assertAlmostEqual(actual, wanted, places=7)
        self.assertEqual(db.execute("SELECT coordinateReferenceSystem FROM network WHERE record_type='network'").fetchone(),
                         ("EPSG:4978",))
        self.assertEqual(db.execute("SELECT name FROM sqlite_master WHERE type='table' ORDER BY name").fetchall(),
                         [("events",), ("links",), ("network",), ("nodes",)])

    def test_arbitrary_nested_columns_and_container_values(self):
        xml = NETWORK.replace('<nodes>', '<nodes custom="nodes">').replace('<links>', '<links capperiod="01:00:00">')
        xml = xml.replace('freespeed="1.0e1"/>', 'freespeed="1.0e1" permlanes="02"><attributes>'
                          '<attribute name="origid">00042</attribute>'
                          '<attribute name="averageElevation">001.50</attribute>'
                          '<attribute name="type">residential</attribute>'
                          '<attribute name="empty"/>'
                          '<attribute name="a&quot;b">quoted</attribute>'
                          '<attribute name="custom">  keep whitespace  </attribute></attributes></link>')
        db = self.load(xml)
        self.assertEqual(db.execute(
            'SELECT id,"from","to",freespeed,permlanes,origid,averageElevation,type,empty,"a""b",custom '
            "FROM links").fetchone(),
            ("a", "a", "b", "1.0e1", "02", "00042", "001.50", "residential", "", "quoted", "  keep whitespace  "))
        self.assertEqual(db.execute("SELECT custom FROM network WHERE record_type='nodes'").fetchone(), ("nodes",))
        self.assertEqual(db.execute("SELECT capperiod FROM network WHERE record_type='links'").fetchone(), ("01:00:00",))

    def test_namespaced_attributes(self):
        db = self.load(NETWORK.replace('<network>', '<network xmlns="urn:matsim" xmlns:c="urn:custom" c:flag="yes">'))
        self.assertEqual(db.execute('SELECT "{urn:custom}flag" FROM network WHERE record_type=\'network\'').fetchone(), ("yes",))

    def test_collisions_fail(self):
        for nested in ('<attribute name="id">other</attribute>', '<attribute name="ID">other</attribute>',
                       '<attribute name="origid">1</attribute><attribute name="origid">2</attribute>',
                       '<attribute name="freespeed">other</attribute>'):
            xml = NETWORK.replace('freespeed="1.0e1"/>', 'freespeed="1.0e1"><attributes>' + nested + '</attributes></link>')
            with self.subTest(nested=nested), self.assertRaises(ValueError):
                self.load(xml)

    def test_source_rowid_attribute_does_not_affect_coordinate_batches(self):
        db = self.load(NETWORK.replace('id="a" x=', 'id="a" rowid="source-value" x='))
        self.assertEqual(db.execute("SELECT rowid FROM nodes WHERE id='a'").fetchone(), ("source-value",))
        self.assertGreater(float(db.execute("SELECT x FROM nodes WHERE id='a'").fetchone()[0]), 6_000_000)

    def test_overlapping_node_and_link_ids(self):
        db = self.load()
        self.assertEqual(db.execute("SELECT id FROM nodes WHERE id='a' UNION ALL SELECT id FROM links WHERE id='a'").fetchall(),
                         [("a",), ("a",)])
        self.assertEqual(db.execute("SELECT name FROM sqlite_master WHERE type='trigger'").fetchall(), [])

    def test_columns_are_independent_between_nodes_and_links(self):
        xml = NETWORK.replace('x="001.25"', 'x="001.25" custom="node"')
        xml = xml.replace('freespeed="1.0e1"/>',
                          'freespeed="1.0e1"><attributes><attribute name="CUSTOM">link</attribute>'
                          '<attribute name="record_type">source value</attribute></attributes></link>')
        db = self.load(xml)
        self.assertEqual(db.execute("SELECT custom FROM nodes WHERE id='a'").fetchone(), ("node",))
        self.assertEqual(db.execute("SELECT CUSTOM,record_type FROM links WHERE id='a'").fetchone(),
                         ("link", "source value"))

    def test_invalid_coordinates(self):
        for old, new in (('x="001.25"', 'x="nan"'), ('y="20.5"', 'y="inf"'), ('z="7.25"', 'z="-inf"'),
                         ('lat="59.75"', 'lat="91"'), ('x="001.25"', '')):
            with self.subTest(old=old), self.assertRaises(ValueError):
                self.load(NETWORK.replace(old, new))

    def test_crs_override_is_accepted(self):
        with patch.object(sys, "argv", [str(SCRIPT), "--network-crs", "EPSG:3006"]):
            self.assertEqual(importer.parse_args().network_crs, "EPSG:3006")

    def test_missing_crs_requires_override(self):
        xml = NETWORK.replace('<attributes><attribute name="coordinateReferenceSystem">EPSG:3857</attribute></attributes>', '')
        with self.assertRaisesRegex(ValueError, "missing source CRS"):
            self.load(xml)
        db = self.load(xml, "EPSG:3857")
        self.assertEqual(db.execute("SELECT coordinateReferenceSystem FROM network WHERE record_type='network'").fetchone(),
                         ("EPSG:4978",))

    def test_crs_metadata_after_nodes_and_override_precedence(self):
        declaration = '<attributes><attribute name="coordinateReferenceSystem">EPSG:3857</attribute></attributes>'
        xml = NETWORK.replace(declaration, '').replace('</network>', declaration + '</network>')
        db = self.load(xml)
        self.assertGreater(float(db.execute("SELECT x FROM nodes WHERE id='a'").fetchone()[0]), 6_000_000)
        db = self.load(xml.replace('EPSG:3857', 'Atlantis'), "EPSG:3857")
        self.assertEqual(db.execute("SELECT coordinateReferenceSystem FROM network WHERE record_type='network'").fetchone()[0], "EPSG:4978")

    def test_geographic_axes_height_and_zero_height_default(self):
        xml = NETWORK.replace('x="001.25" y="20.5" z="7.25"', 'lon="0" lat="0" z="10"')
        xml = xml.replace('lon="16.25" lat="59.75"', 'lon="90" lat="0"')
        db = self.load(xml)
        a, b = [tuple(map(float, row)) for row in db.execute("SELECT x,y,z FROM nodes ORDER BY id")]
        self.assertEqual(a, (6378147.0, 0.0, 0.0))
        self.assertAlmostEqual(b[0], 0.0, places=7)
        self.assertAlmostEqual(b[1], 6378137.0, places=7)
        self.assertEqual(b[2], 0.0)

    def test_sweref_and_utm_source_are_converted(self):
        from math import cos, sin, radians, sqrt
        # The supplied Eskilstuna sample independently located near 16.49038 E / 59.39188 N.
        xml = NETWORK.replace('x="001.25" y="20.5" z="7.25"',
            'x="584646.2295957389" y="6584636.820382627" z="11.441939353942871"')
        lat, lon, height = radians(59.39187833), radians(16.49038010), 11.441939353942871
        radius = 6378137 / sqrt(1 - 6.6943799901413165e-3 * sin(lat)**2)
        expected = ((radius + height)*cos(lat)*cos(lon), (radius + height)*cos(lat)*sin(lon),
                    (radius*(1 - 6.6943799901413165e-3) + height)*sin(lat))
        for crs in ("EPSG:3006", "EPSG:32633"):
            db = self.load(xml, crs)
            actual = map(float, db.execute("SELECT x,y,z FROM nodes WHERE id='a'").fetchone())
            for component, wanted in zip(actual, expected):
                self.assertAlmostEqual(component, wanted, delta=0.01)

    def test_ecef_source_is_not_converted_twice(self):
        xml = NETWORK.replace('EPSG:3857', 'EPSG:4978').replace('x="001.25" y="20.5" z="7.25"',
            'x="6378147" y="0" z="0"')
        db = self.load(xml)
        self.assertEqual(tuple(map(float, db.execute("SELECT x,y,z FROM nodes WHERE id='a'").fetchone())),
                         (6378147.0, 0.0, 0.0))
        with self.assertRaisesRegex(ValueError, "require z"):
            self.load(xml.replace(' z="0"', ''))

    def test_invalid_projection_does_not_publish_coordinates(self):
        from pyproj.exceptions import ProjError
        with self.assertRaises(ProjError):
            self.load(NETWORK.replace('EPSG:3857', 'not-a-crs'))
        with self.assertRaises(ProjError):
            self.load(NETWORK.replace('EPSG:3857', 'EPSG:4326').replace('y="20.5"', 'y="91"'))


if __name__ == "__main__":
    unittest.main()
