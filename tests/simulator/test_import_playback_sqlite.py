import importlib.util
import io
import math
import sqlite3
import sys
import tempfile
import unittest
import xml.etree.ElementTree as ET
from contextlib import closing, redirect_stdout
from pathlib import Path
from unittest.mock import patch

SCRIPT_PATH = Path(__file__).resolve().parents[2] / "simulator" / "scripts" / "import_playback_sqlite.py"
SPEC = importlib.util.spec_from_file_location("import_playback_sqlite", SCRIPT_PATH)
importer = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(importer)

NETWORK = (
    '<network name="city"><nodes><node id="1" lon="16" lat="59"/>'
    '<node id="2" lon="17" lat="60"/><node id="isolated" lon="0" lat="0"/></nodes>'
    '<links><link id="road" from="1" to="2" length="100" freespeed="10"><attributes>'
    '<attribute name="origid" class="java.lang.String">1190023434</attribute>'
    '<attribute name="accessibility" class="java.lang.Double">0.5938</attribute></attributes></link>'
    '<link id="road-back" from="2" to="1" length="100" freespeed="5"/></links></network>'
)


class ImportPlaybackSqliteTests(unittest.TestCase):
    def setUp(self):
        self.temporary_directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary_directory.cleanup)
        self.root = Path(self.temporary_directory.name)
        self.events_directory = self.root / "input" / "event_files"
        self.events_directory.mkdir(parents=True)
        self.network_path = self.root / "input" / "network_file" / "network.xml"
        self.network_path.parent.mkdir()
        self.network_path.write_text(NETWORK, encoding="utf-8")
        self.output_directory = self.root / "output"

    def write_events(self, name="city.xml", vehicle="7", time=1):
        path = self.events_directory / name
        path.write_text(
            f'<events><event time="{time}" type="entered link" vehicle="{vehicle}" link="road"/>'
            f'<event time="{time + 1}" type="vehicle leaves traffic" vehicle="{vehicle}" '
            'link="road" relativePosition="1"/></events>', encoding="utf-8")
        return path

    def run_import(self, extra_args=()):
        arguments = [str(SCRIPT_PATH), "--events", str(self.events_directory),
                     "--network", str(self.network_path), "--output", str(self.output_directory), *extra_args]
        with patch.object(sys, "argv", arguments), redirect_stdout(io.StringIO()):
            importer.main()

    def rows(self, sql, database="city.sqlite"):
        with closing(sqlite3.connect(self.output_directory / database)) as connection:
            return connection.execute(sql).fetchall()

    def test_published_schema_and_indexes(self):
        self.write_events()
        self.run_import()
        self.assertEqual(self.rows("PRAGMA quick_check"), [("ok",)])
        self.assertEqual([row[2] for row in self.rows("PRAGMA index_info(events_time)")], ["time", "event_id"])
        self.assertEqual([row[2] for row in self.rows("PRAGMA index_info(events_vehicle_time)")],
                         ["vehicle_id", "time", "event_id"])

    def test_events_keep_all_movement_types_without_pairing_and_across_batches(self):
        path = self.events_directory / "city.xml"
        path.write_text('''<events>
          <event time="0" type="actend" person="7"/>
          <event time="1" type="vehicle enters traffic" vehicle="7_bicycle" link="road" relativePosition="0.5"/>
          <event time="1" type="entered link" vehicle="7" link="road"/>
          <event time="1" type="left link" vehicle="7" link="road"/>
          <event time="1" type="entered link" vehicle="7" link="road-back"/>
          <event time="2" type="vehicle leaves traffic" vehicle="7_bicycle" link="road"/>
          <event time="3" type="entered link" vehicle="7" link="road"/>
          <event time="4" type="vehicle enters traffic" vehicle="8" link="road"/>
        </events>''', encoding="utf-8")
        expected = [(1, 0, "actend", None, None, None),
                    (2, 1, "vehicle enters traffic", "7_bicycle", "road", 0.5),
                    (3, 1, "entered link", "7", "road", None),
                    (4, 1, "left link", "7", "road", None),
                    (5, 1, "entered link", "7", "road-back", None),
                    (6, 2, "vehicle leaves traffic", "7_bicycle", "road", None),
                    (7, 3, "entered link", "7", "road", None),
                    (8, 4, "vehicle enters traffic", "8", "road", None)]
        for batch_size in (1, 3, 50000):
            with self.subTest(batch_size=batch_size):
                self.run_import(("--batch-size", str(batch_size)))
                self.assertEqual(self.rows("SELECT event_id,time,event_type,vehicle_id,link_id,relative_position FROM events ORDER BY time,event_id"), expected)
                self.assertEqual(self.rows("SELECT e.event_id,n.freespeed FROM events e "
                                           "JOIN links n ON e.link_id=n.id WHERE e.event_id=5"), [(5, "5")])

    def test_all_event_types_are_retained_without_attribute_json(self):
        path = self.write_events()
        path.write_text(path.read_text().replace('</events>',
            '<event time="3" type="actstart" person="p&amp;x" actType="home" facility="f"/>'
            '<event time="3" type="custom event" amount="-2.50" detail="a&amp;b"/>'
            '<event time="4" type="PersonEntersVehicle" person="p" vehicle="bus"/>'
            '<event time="5" type="entered link" person="p" link="road"/></events>'), encoding="utf-8")
        self.run_import(("--batch-size", "1"))
        rows = self.rows("SELECT event_type,vehicle_id,person_id FROM events ORDER BY event_id")
        self.assertEqual(len(rows), 6)
        self.assertEqual([row[0] for row in rows],
                         ["entered link", "vehicle leaves traffic", "actstart", "custom event",
                          "PersonEntersVehicle", "entered link"])
        columns = {row[1]: row[2] for row in self.rows("PRAGMA table_info(events)")}
        self.assertEqual(columns["event_type"], "TEXT")
        self.assertNotIn("event_type_name", columns)
        self.assertNotIn("attributes_json", columns)
        self.assertNotIn("agent_id", columns)
        self.assertEqual(columns["vehicle_id"], "TEXT")
        self.assertEqual(rows[2][:3], ("actstart", None, "p&x"))
        self.assertEqual(rows[4][:3], ("PersonEntersVehicle", "bus", "p"))
        self.assertEqual(rows[5][:3], ("entered link", None, "p"))
        self.assertEqual((self.output_directory / "city.import.jsonl").read_text(), "")

    def test_limit_keeps_full_network_and_unmatched_entry_per_file(self):
        self.write_events("first.xml")
        self.write_events("second.xml", "8", 3)
        self.run_import(("--limit-events", "1"))
        for database, time in (("first.sqlite", 1), ("second.sqlite", 3)):
            self.assertEqual(self.rows("SELECT time,event_type FROM events", database), [(time, "entered link")])
            self.assertEqual(self.rows("SELECT (SELECT count(*) FROM nodes),(SELECT count(*) FROM links)", database), [(3, 2)])

    def test_multiple_files_reuse_network_and_preserve_output_names(self):
        self.write_events("city.day 1.xml", "bus-1")
        self.write_events("town.XML", "car-2")
        with patch.object(importer, "import_network", wraps=importer.import_network) as load:
            self.run_import()
        load.assert_called_once()
        self.assertEqual(sorted(p.name for p in self.output_directory.glob("*.sqlite")),
                         ["city.day 1.sqlite", "town.sqlite"])
        for name, agent in (("city.day 1.sqlite", "bus-1"), ("town.sqlite", "car-2")):
            self.assertEqual(self.rows("SELECT DISTINCT vehicle_id FROM events", name), [(agent,)])
        self.assertFalse(list(self.output_directory.glob(".playback-import-*")))

    def test_scenario_folders_use_their_own_network(self):
        source = self.write_events().read_text()
        scenario_root = self.root / "scenarios"
        for name, way_id, speed in (("first", 123, 12), ("second", 456, 6)):
            scenario = scenario_root / name
            scenario.mkdir(parents=True)
            (scenario / "events.xml").write_text(source)
            (scenario / "network.xml").write_text(
                NETWORK.replace("1190023434", str(way_id)).replace('freespeed="10"', f'freespeed="{speed}"'))
        arguments = [str(SCRIPT_PATH), "--events", str(scenario_root), "--output", str(self.output_directory)]
        with patch.object(sys, "argv", arguments), redirect_stdout(io.StringIO()):
            importer.main()
        for name, way_id, speed in (("first", 123, 12), ("second", 456, 6)):
            self.assertEqual(self.rows("SELECT origid,freespeed,accessibility FROM links WHERE id='road'",
                                       f"{name}.sqlite"), [(str(way_id), str(speed), "0.5938")])

    def test_shared_override_discovers_nested_scenarios(self):
        source = self.write_events().read_text()
        for name in ("a", "b"):
            folder = self.events_directory / name
            folder.mkdir()
            (folder / "events.xml").write_text(source)
            (folder / "network.xml").write_text("<invalid")
        self.run_import()
        self.assertEqual(sorted(p.name for p in self.output_directory.glob("*.sqlite")), ["a.sqlite", "b.sqlite"])

    def test_string_and_large_ids_are_preserved(self):
        for node_id in ("west", "0001", "9007199254740993", str(2**70), str(-(2**70))):
            with self.subTest(node_id=node_id):
                self.network_path.write_text(NETWORK.replace('id="1"', f'id="{node_id}"')
                                             .replace('from="1"', f'from="{node_id}"')
                                             .replace('to="1"', f'to="{node_id}"'))
                self.write_events(vehicle="0007_bicycle")
                self.run_import()
                self.assertEqual(self.rows("SELECT [from] FROM links WHERE id='road'"), [(node_id,)])
                self.assertEqual(self.rows("SELECT DISTINCT vehicle_id FROM events"), [("0007_bicycle",)])

    def test_invalid_network_preserves_existing_database(self):
        self.write_events()
        self.run_import()
        output = self.output_directory / "city.sqlite"
        original = output.read_bytes()
        variants = [NETWORK.replace('from="1"', 'from="unknown"'), NETWORK.replace(' from="1"', ''),
                    NETWORK.replace('lon="16" lat="59"', ''), NETWORK.replace('lon="16"', 'lon="inf"'),
                    NETWORK.replace('id="2"', 'id="1"'), NETWORK.replace('id="road-back"', 'id="road"'),
                    '<other/>', '<network><broken']
        for field in ('length="100"', 'freespeed="10"'):
            variants.extend([NETWORK.replace(field, ''), NETWORK.replace(field, field.split('=')[0] + '="-1"'),
                             NETWORK.replace(field, field.split('=')[0] + '="nan"'),
                             NETWORK.replace(field, field.split('=')[0] + '="inf"')])
        for xml in variants:
            with self.subTest(xml=xml):
                self.network_path.write_text(xml)
                with self.assertRaises((ValueError, sqlite3.IntegrityError, ET.ParseError)):
                    self.run_import()
                self.assertEqual(output.read_bytes(), original)
                self.assertFalse(list(self.output_directory.glob(".playback-import-*")))

    def test_invalid_events_after_committed_batches_preserve_old_database(self):
        path = self.write_events()
        self.run_import()
        original = (self.output_directory / "city.sqlite").read_bytes()
        valid_prefix = '<events><event time="1" type="entered link" vehicle="7" link="road"/>'
        invalid = ['<event time="2" type="entered link" vehicle="7" link="unknown"/></events>',
                   '<event time="nan" type="entered link" vehicle="7" link="road"/></events>',
                   '<event type="entered link" vehicle="7" link="road"/></events>',
                   '<event time="2" type="vehicle enters traffic" vehicle="7" link="road" relativePosition="1.1"/></events>',
                   '<event time="2" type="vehicle enters traffic" vehicle="7" link="road" relativePosition="nan"/></events>',
                   '<broken']
        for suffix in invalid:
            with self.subTest(suffix=suffix):
                path.write_text(valid_prefix + suffix)
                with self.assertRaises((ValueError, ET.ParseError)):
                    self.run_import(("--batch-size", "1"))
                self.assertEqual((self.output_directory / "city.sqlite").read_bytes(), original)

    def test_replace_failure_preserves_database_and_cleans_temporary_files(self):
        self.write_events()
        self.run_import()
        output = self.output_directory / "city.sqlite"
        original = output.read_bytes()
        self.write_events(vehicle="replacement")
        with patch.object(importer.os, "replace", side_effect=PermissionError("sharing violation")):
            with self.assertRaisesRegex(RuntimeError, "Close programs"):
                self.run_import()
        self.assertEqual(output.read_bytes(), original)
        self.assertFalse(list(self.output_directory.glob(".playback-import-*")))

    def test_database_publish_failure_restores_previous_diagnostics(self):
        path = self.write_events()
        path.write_text(path.read_text().replace('</events>',
                        '<event time="3" type="entered link" link="road"/></events>'))
        self.run_import()
        output = self.output_directory / "city.sqlite"
        diagnostics = output.with_suffix(".import.jsonl")
        original_db, original_diagnostics = output.read_bytes(), diagnostics.read_bytes()
        self.write_events(vehicle="replacement")
        replace = importer.os.replace

        def locked_database(source, destination):
            if Path(destination) == output:
                raise PermissionError("database is locked")
            return replace(source, destination)

        with patch.object(importer.os, "replace", side_effect=locked_database):
            with self.assertRaisesRegex(RuntimeError, "Close programs"):
                self.run_import()
        self.assertEqual(output.read_bytes(), original_db)
        self.assertEqual(diagnostics.read_bytes(), original_diagnostics)
        self.run_import()
        self.assertEqual(diagnostics.read_bytes(), b"")

    def test_links_before_nodes_and_zero_length_speed_are_valid(self):
        xml = ET.fromstring(NETWORK)
        nodes = xml.find("nodes")
        xml.remove(nodes)
        xml.append(nodes)
        xml.find("links/link").set("length", "0")
        xml.find("links/link").set("freespeed", "0")
        self.network_path.write_text(ET.tostring(xml, encoding="unicode"))
        self.write_events()
        self.run_import()
        self.assertEqual(self.rows("SELECT length,freespeed FROM links WHERE id='road'"), [("0", "0")])

    def test_foreign_namespace_elements_do_not_become_network_records(self):
        self.network_path.write_text(NETWORK.replace('<nodes>',
                                    '<nodes><x:node xmlns:x="urn:custom" id="metadata"/>'))
        self.write_events()
        self.run_import()
        self.assertEqual(self.rows("SELECT count(*) FROM network"), [(3,)])
        self.assertEqual(self.rows("SELECT id FROM nodes WHERE id='metadata'"), [])

    def test_empty_event_file_and_unknown_link_for_every_event_type(self):
        path = self.events_directory / "city.xml"
        path.write_text("<events/>")
        self.run_import()
        self.assertEqual(self.rows("SELECT count(*) FROM events"), [(0,)])
        self.assertEqual(self.rows("SELECT (SELECT count(*) FROM nodes),(SELECT count(*) FROM links)"), [(3, 2)])
        original = (self.output_directory / "city.sqlite").read_bytes()
        for event_type in ("entered link", "left link", "vehicle enters traffic", "vehicle leaves traffic",
                           "actstart", "PersonEntersVehicle", "custom event"):
            path.write_text(f'<events><event time="1" type="{event_type}" vehicle="7" link="missing"/></events>')
            with self.assertRaisesRegex(ValueError, "Event 1 references unknown network link"):
                self.run_import()
            self.assertEqual((self.output_directory / "city.sqlite").read_bytes(), original)

    def test_optional_attributes_are_imported_for_any_event_type(self):
        path = self.events_directory / "city.xml"
        event_types = ("entered link", "actstart", "PersonEntersVehicle", "custom event")
        source = ET.Element("events")
        expected = []
        for event_type in event_types:
            for attributes, link, position in (
                ({}, None, None),
                ({"link": "road"}, "road", None),
                ({"relativePosition": "0"}, None, 0),
                ({"link": "road", "relativePosition": "0.5"}, "road", 0.5),
                ({"relativePosition": "1"}, None, 1),
            ):
                ET.SubElement(source, "event", time="1", type=event_type, **attributes)
                expected.append((event_type, link, position))
        path.write_text(ET.tostring(source, encoding="unicode"))
        for batch_size in (1, 3, 50000):
            with self.subTest(batch_size=batch_size):
                self.run_import(("--batch-size", str(batch_size)))
                self.assertEqual(self.rows(
                    "SELECT event_type,link_id,relative_position FROM events ORDER BY event_id"), expected)

    def test_invalid_present_attributes_preserve_previous_database(self):
        path = self.write_events()
        self.run_import()
        original = (self.output_directory / "city.sqlite").read_bytes()
        for event_type in ("entered link", "actstart", "custom event"):
            for attributes in (
                {"link": ""}, {"link": "missing"}, {"link": "isolated"},
                *({"relativePosition": value} for value in ("", "nan", "inf", "-inf", "-0.1", "1.1", "bad")),
            ):
                with self.subTest(event_type=event_type, attributes=attributes):
                    source = ET.Element("events")
                    ET.SubElement(source, "event", time="0", type="custom event")
                    ET.SubElement(source, "event", time="1", type=event_type, **attributes)
                    path.write_text(ET.tostring(source, encoding="unicode"))
                    with self.assertRaises(ValueError):
                        self.run_import(("--batch-size", "1"))
                    self.assertEqual((self.output_directory / "city.sqlite").read_bytes(), original)

    def test_failed_ecef_conversion_preserves_previous_database(self):
        self.write_events()
        self.run_import()
        output = self.output_directory / "city.sqlite"
        original = output.read_bytes()
        self.network_path.write_text(NETWORK.replace('lon="16" lat="59"', 'x="584646" y="6584636"'))
        with self.assertRaisesRegex(ValueError, "missing source CRS"):
            self.run_import()
        self.assertEqual(output.read_bytes(), original)
        self.run_import(("--network-crs", "EPSG:3006"))
        point = self.rows("SELECT x,y,z FROM nodes WHERE id='1'")[0]
        self.assertTrue(all(math.isfinite(float(value)) for value in point))
        self.assertEqual(self.rows("SELECT coordinateReferenceSystem FROM network WHERE record_type='network'"),
                         [("EPSG:4978",)])

    def test_old_sqlite_sidecars_are_not_deleted_or_attached_to_new_database(self):
        self.write_events()
        self.run_import()
        output = self.output_directory / "city.sqlite"
        original = output.read_bytes()
        for suffix in ("-wal", "-shm", "-journal"):
            sidecar = Path(str(output) + suffix)
            sidecar.write_bytes(b"keep journal")
            with self.assertRaisesRegex(RuntimeError, "recover its journal"):
                self.run_import()
            self.assertEqual(output.read_bytes(), original)
            self.assertEqual(sidecar.read_bytes(), b"keep journal")
            sidecar.unlink()

    def test_busy_database_fails_before_network_import(self):
        self.write_events()
        self.run_import()
        output = self.output_directory / "city.sqlite"
        original = output.read_bytes()
        with closing(sqlite3.connect(output)) as busy:
            busy.execute("BEGIN EXCLUSIVE")
            with patch.object(importer, "import_network") as load:
                with self.assertRaisesRegex(RuntimeError, "Close programs"):
                    self.run_import()
                load.assert_not_called()
            busy.rollback()
        self.assertEqual(output.read_bytes(), original)

    def test_all_destinations_are_checked_before_import(self):
        self.write_events("first.xml")
        self.write_events("second.xml")
        self.output_directory.mkdir()
        sidecar = self.output_directory / "second.sqlite-wal"
        sidecar.write_bytes(b"preserve")
        with patch.object(importer, "import_network") as load:
            with self.assertRaisesRegex(RuntimeError, "recover its journal"):
                self.run_import()
            load.assert_not_called()
        self.assertFalse((self.output_directory / "first.sqlite").exists())
        self.assertEqual(sidecar.read_bytes(), b"preserve")

    def test_progress_reports_network_events_and_publication(self):
        self.network_path.write_text('<network><nodes>' + ''.join(
            f'<node id="{index}" lon="0" lat="0"/>' for index in range(1000)) + '</nodes><links/></network>')
        path = self.events_directory / "city.xml"
        path.write_text('<events>' + '<event time="1" type="custom"/>' * 1000 + '</events>')
        output = io.StringIO()
        with patch.object(sys, "argv", [str(SCRIPT_PATH), "--events", str(path),
                "--network", str(self.network_path), "--output", str(self.output_directory)]), \
                patch.object(importer.time, "monotonic", side_effect=range(0, 1000, 3)), redirect_stdout(output):
            importer.main()
        text = output.getvalue()
        for message in ("Checking 1 output", "Network: 1,000 nodes", "Events: 1,000 imported",
                        "Building event indexes", "Publishing"):
            self.assertIn(message, text)

    def test_output_name_conflicts_are_checked_before_import(self):
        first = self.write_events()
        other = self.root / "other"
        other.mkdir()
        second = other / "CITY.xml"
        second.write_text(first.read_text())
        self.output_directory.mkdir()
        existing = self.output_directory / "city.sqlite"
        existing.write_bytes(b"keep database")
        with self.assertRaisesRegex(ValueError, "same output database"):
            self.run_import(("--events", str(first), str(second)))
        self.assertEqual(existing.read_bytes(), b"keep database")

    def test_single_file_reimport_leaves_other_files_untouched(self):
        first = self.write_events("first.xml")
        second = self.write_events("second.xml")
        self.run_import()
        original = (self.output_directory / "second.sqlite").read_bytes()
        second.write_text("<invalid")
        self.write_events("third.xml")
        self.write_events("first.xml", "replacement", 10)
        self.run_import(("--events", str(first)))
        self.assertEqual(sorted(p.name for p in self.output_directory.glob("*.sqlite")), ["first.sqlite", "second.sqlite"])
        self.assertEqual((self.output_directory / "second.sqlite").read_bytes(), original)
        self.assertEqual(self.rows("SELECT vehicle_id,time FROM events ORDER BY time", "first.sqlite"),
                         [("replacement", 10), ("replacement", 11)])

    def test_missing_events_or_network_does_not_create_output(self):
        with self.assertRaisesRegex(FileNotFoundError, "No MATSim events XML"):
            self.run_import()
        self.write_events()
        self.network_path.unlink()
        with self.assertRaisesRegex(FileNotFoundError, "network XML not found"):
            self.run_import()
        self.assertFalse(self.output_directory.exists())

    def test_defaults_are_independent_of_working_directory(self):
        self.write_events("events.xml")
        (self.events_directory / "network.xml").write_text(NETWORK)
        with patch.object(importer, "DEFAULT_EVENTS_DIRECTORY", self.events_directory), \
                patch.object(importer, "DEFAULT_OUTPUT_DIRECTORY", self.output_directory), \
                patch.object(sys, "argv", [str(SCRIPT_PATH)]), \
                patch("os.getcwd", return_value=str(self.events_directory)), redirect_stdout(io.StringIO()):
            importer.main()
        self.assertTrue((self.output_directory / "event_files.sqlite").exists())
        self.assertFalse((self.events_directory / "output").exists())

    def test_cli_defaults_and_invalid_limits(self):
        with patch.object(sys, "argv", [str(SCRIPT_PATH)]):
            args = importer.parse_args()
        self.assertEqual(args.events, [importer.SIMULATOR_ROOT / "input"])
        self.assertIsNone(args.network)
        self.assertEqual(args.output, importer.SIMULATOR_ROOT / "output")
        for option, value in (("--batch-size", "0"), ("--batch-size", "-1"), ("--limit-events", "-1")):
            with patch.object(sys, "argv", [str(SCRIPT_PATH), option, value]), patch("sys.stderr", io.StringIO()):
                with self.assertRaises(SystemExit):
                    importer.parse_args()


if __name__ == "__main__":
    unittest.main()
