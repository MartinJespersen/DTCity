#!/usr/bin/env python3

import argparse
import math
import os
import shutil
import sqlite3
import tempfile
import time
import xml.etree.ElementTree as ET
from contextlib import closing
from pathlib import Path

try:
    from pyproj import CRS, Transformer
except ImportError as error:
    raise SystemExit("ECEF import requires pyproj; install with: py -m pip install pyproj") from error

SIMULATOR_ROOT = Path(__file__).resolve().parent.parent
DEFAULT_EVENTS_DIRECTORY = SIMULATOR_ROOT / "input"
DEFAULT_OUTPUT_DIRECTORY = SIMULATOR_ROOT / "output"



def parse_args():
    parser = argparse.ArgumentParser(description="Build one SQLite scenario database per MATSim events XML file.")
    parser.add_argument("--events", nargs="+", default=[DEFAULT_EVENTS_DIRECTORY],
                        help="Events files or scenario folders; default: simulator/input")
    parser.add_argument("--network", help="Shared network override; otherwise network.xml beside each events file")
    parser.add_argument("--network-crs", help="Source CRS override for x/y, e.g. EPSG:3006; output is always ECEF (EPSG:4978)")
    parser.add_argument("--output", default=DEFAULT_OUTPUT_DIRECTORY, help="Output folder; default: simulator/output")
    parser.add_argument("--limit-events", type=int, default=0, help="Maximum events scanned per file; 0 means all")
    parser.add_argument("--batch-size", type=int, default=50000)
    args = parser.parse_args()
    if args.limit_events < 0:
        parser.error("--limit-events must be non-negative")
    if args.batch_size <= 0:
        parser.error("--batch-size must be positive")
    return args


def resolve_input_path(path_value):
    path = Path(path_value)
    if path.is_absolute():
        return path.resolve()
    cwd_candidate = Path.cwd() / path
    if cwd_candidate.exists():
        return cwd_candidate.resolve()
    return (SIMULATOR_ROOT / path).resolve()


def discover_event_files(path_values, excluded_paths):
    """Discover scenario events, retaining flat XML folder support for a shared network."""
    events_paths = set()
    for path_value in path_values:
        path = resolve_input_path(path_value)
        if path.is_dir():
            candidates = sorted(path.rglob("events.xml"))
            if not candidates and excluded_paths:
                candidates = sorted(path.iterdir())
        elif path.is_file():
            candidates = [path]
        else:
            raise FileNotFoundError(f"MATSim events path not found: {path}")
        for candidate in candidates:
            if (candidate.is_file() and candidate.suffix.lower() == ".xml"
                    and candidate.name.lower() != "network.xml"):
                events_path = candidate.resolve()
                if events_path not in excluded_paths:
                    events_paths.add(events_path)
    if not events_paths:
        raise FileNotFoundError("No MATSim events XML files found in the events paths")
    return sorted(events_paths)


def create_schema(connection):
    connection.execute("PRAGMA foreign_keys = ON")
    connection.executescript("""
        CREATE TABLE network (
          record_type TEXT PRIMARY KEY NOT NULL
        );
        CREATE TABLE nodes (
          id TEXT PRIMARY KEY NOT NULL,
          x TEXT, y TEXT, z TEXT
        );
        CREATE TABLE links (
          id TEXT PRIMARY KEY NOT NULL
        );
        CREATE TABLE events (
          event_id INTEGER PRIMARY KEY,
          time REAL NOT NULL,
          event_type TEXT NOT NULL,
          vehicle_id TEXT,
          link_id TEXT,
          relative_position REAL CHECK(relative_position BETWEEN 0 AND 1),
          person_id TEXT
        );
    """)


def import_network(connection, network_path, source_crs=None):
    """Import source attributes, replacing node x/y/z with WGS84 ECEF metres."""
    parents = []
    table_columns = {
        "network": {"record_type": "record_type"},
        "nodes": {name: name for name in ("id", "x", "y", "z")},
        "links": {"id": "id"},
    }
    node_count = link_count = 0
    started_at = last_report = time.monotonic()
    print(f"Reading network {network_path}...", flush=True)
    with open(network_path, "rb") as source:
        for event, element in ET.iterparse(source, events=("start", "end")):
            if event == "start":
                if not parents:
                    if _local_name(element.tag) != "network":
                        raise ValueError("Expected a network XML root")
                    root_tag = element.tag
                parents.append(element)
                continue

            path = tuple(parent.tag for parent in parents)
            local_path = tuple(_local_name(tag) for tag in path)
            is_record = local_path in (
                ("network",), ("network", "nodes"), ("network", "links"),
                ("network", "nodes", "node"), ("network", "links", "link"))
            is_record = is_record and path == tuple(_qualified_name(root_tag, name) for name in local_path)
            if is_record:
                record_type = local_path[-1]
                values = dict(element.attrib)
                # MATSim custom attributes belong to their owning record.
                for attributes in element.findall(_qualified_name(root_tag, "attributes")):
                    for attribute in attributes:
                        if attribute.tag != _qualified_name(root_tag, "attribute"):
                            raise ValueError(f"Unsupported nested element: {attribute.tag}")
                        name = attribute.get("name")
                        if not name or name in values:
                            raise ValueError(f"Missing or duplicate attribute name: {name!r}")
                        if len(attribute):
                            raise ValueError(f"Non-scalar nested attribute: {name!r}")
                        values[name] = attribute.text if attribute.text is not None else ""
                if record_type not in ("node", "link") and "record_type" in values:
                    raise ValueError("XML attribute record_type conflicts with the row discriminator")
                if record_type == "node":
                    if not values.get("id"):
                        raise ValueError("Network node requires an id")
                    for key in ("x", "y", "z", "lon", "lat"):
                        if key in values:
                            number = _finite_number(values[key], f"Node {values['id']!r} {key}")
                            if (key == "lat" and not -90 <= number <= 90 or
                                    key == "lon" and not -180 <= number <= 180):
                                raise ValueError("Invalid geographic coordinates")
                    if not ({"x", "y"} <= values.keys() or {"lon", "lat"} <= values.keys()):
                        raise ValueError(f"Network node {values['id']!r} requires lon/lat or x/y coordinates")
                    node_count += 1
                elif record_type == "link":
                    if not all(values.get(key) for key in ("id", "from", "to")):
                        raise ValueError("Network link requires id, from, and to attributes")
                    for key in ("length", "freespeed"):
                        if _finite_number(values.get(key), f"Link {values['id']!r} {key}") < 0:
                            raise ValueError(f"Link {key} must be non-negative")
                    link_count += 1

                table = {"node": "nodes", "link": "links"}.get(record_type, "network")
                columns = table_columns[table]
                if table == "network":
                    values = {"record_type": record_type, **values}
                for name in values:
                    # SQLite identifiers are ASCII case insensitive, even quoted.
                    folded = name.translate(str.maketrans("ABCDEFGHIJKLMNOPQRSTUVWXYZ", "abcdefghijklmnopqrstuvwxyz"))
                    if folded in columns and columns[folded] != name:
                        raise ValueError(f"SQLite column name collision: {name!r} and {columns[folded]!r}")
                    if folded not in columns:
                        connection.execute(f"ALTER TABLE {table} ADD COLUMN {_quote_identifier(name)} TEXT")
                        columns[folded] = name
                names = ",".join(_quote_identifier(name) for name in values)
                placeholders = ",".join("?" for _ in values)
                connection.execute(
                    f"INSERT INTO {table}({names}) VALUES ({placeholders})", tuple(values.values()))
                if len(parents) > 1:
                    parents[-2].remove(element)
                element.clear()
                if (node_count + link_count) % 1000 == 0:
                    now = time.monotonic()
                    if now - last_report >= 2:
                        print(f"  Network: {node_count:,} nodes, {link_count:,} links ({now - started_at:.1f}s)", flush=True)
                        last_report = now
            # Keep attribute children until their owner is inserted.
            parents.pop()

    if link_count:
        invalid_link = connection.execute(
            'SELECT l.id FROM links l WHERE ('
            'NOT EXISTS (SELECT 1 FROM nodes n WHERE n.id=l."from") OR '
            'NOT EXISTS (SELECT 1 FROM nodes n WHERE n.id=l."to")) LIMIT 1'
        ).fetchone()
        if invalid_link:
            raise ValueError(f"Network link {invalid_link[0]!r} references unknown endpoint nodes")
    # CRS metadata may follow the nodes in XML; convert before publication.
    _convert_network_coordinates(connection, source_crs)
    connection.commit()
    print(f"  Network complete: {node_count:,} nodes, {link_count:,} links "
          f"({time.monotonic() - started_at:.1f}s)", flush=True)
    return node_count, link_count


def flush_events(connection, event_rows):
    connection.executemany("INSERT INTO events VALUES (?,?,?,?,?,?,?)", event_rows)
    connection.commit()
    event_rows.clear()


def import_events(connection, events_path, limit_events, batch_size, diagnostics):
    """Keep every event type and explicit event fields, preserving source sequence."""
    event_rows = []
    event_count = imported_count = skipped_count = 0
    started_at = last_report = time.monotonic()
    parents = []
    with open(events_path, "rb") as source:
        for event, element in ET.iterparse(source, events=("start", "end")):
            if event == "start":
                if not parents and _local_name(element.tag) != "events":
                    raise ValueError("Expected an events XML root")
                parents.append(element)
                continue
            if _local_name(element.tag) == "event":
                event_count += 1
                type_name = element.get("type")
                if not type_name:
                    raise ValueError(f"Event {event_count} requires a type")
                link_id = element.get("link")
                if link_id is not None and connection.execute(
                        "SELECT 1 FROM links WHERE id=?", (link_id,)).fetchone() is None:
                    raise ValueError(f"Event {event_count} references unknown network link {link_id!r}")
                time_value = _finite_number(element.get("time"), f"Event {event_count} time")
                relative_position = element.get("relativePosition")
                if relative_position is not None:
                    relative_position = _finite_number(relative_position, f"Event {event_count} relativePosition")
                    if not 0 <= relative_position <= 1:
                        raise ValueError(f"Invalid relativePosition in event {event_count}")
                event_rows.append((event_count, time_value, type_name, element.get("vehicle"), link_id,
                                   relative_position, element.get("person")))
                imported_count += 1
                if event_count % 1000 == 0:
                    now = time.monotonic()
                    if now - last_report >= 2:
                        print(f"  Events: {imported_count:,} imported, simulation time {time_value:g}s "
                              f"({now - started_at:.1f}s)", flush=True)
                        last_report = now
                if len(event_rows) >= batch_size:
                    flush_events(connection, event_rows)
            parents.pop()
            if parents:
                parents[-1].remove(element)
            element.clear()
            if limit_events and event_count >= limit_events:
                break
    flush_events(connection, event_rows)
    print(f"  Events complete: {imported_count:,} imported ({time.monotonic() - started_at:.1f}s)", flush=True)
    return event_count, imported_count, skipped_count


def main():
    args = parse_args()
    network_override = resolve_input_path(args.network) if args.network else None
    if network_override and not network_override.is_file():
        raise FileNotFoundError(f"MATSim network XML not found: {network_override}")
    events_paths = discover_event_files(args.events, {network_override} if network_override else set())
    network_paths = [network_override or path.parent / "network.xml" for path in events_paths]
    for network_path in network_paths:
        if not network_path.is_file():
            raise FileNotFoundError(f"MATSim network XML not found: {network_path}")
    output_directory = Path(args.output).resolve()

    # Validate all destination names before creating or replacing any output.
    output_paths = []
    output_names = set()
    input_paths = {*events_paths, *network_paths}
    for events_path in events_paths:
        output_name = (f"{events_path.parent.name}.sqlite" if events_path.name == "events.xml"
                       else events_path.with_suffix(".sqlite").name)
        if output_name.casefold() in output_names:
            raise ValueError(f"Events filenames produce the same output database: {output_name}")
        output_names.add(output_name.casefold())
        output_path = output_directory / output_name
        if any(path.resolve() in input_paths for path in (output_path, output_path.with_suffix(".import.jsonl"))):
            raise ValueError("Output database or diagnostics must not overwrite an input file")
        output_paths.append(output_path)

    output_directory.mkdir(parents=True, exist_ok=True)
    print(f"Checking {len(output_paths)} output database(s)...", flush=True)
    for output_path in output_paths:
        _check_output_available(output_path)
    # Cache one network on disk, not in an additional Python object graph. SQLite
    # backup copies it to each scenario without reparsing a shared XML network.
    with tempfile.TemporaryDirectory(prefix=".playback-import-", dir=output_directory) as temporary_directory:
        temporary_directory = Path(temporary_directory)
        cache_path = temporary_directory / "network.sqlite"
        loaded_network_path = None
        for events_path, network_path, output_path in zip(events_paths, network_paths, output_paths):
            if network_path != loaded_network_path:
                cache_path.unlink(missing_ok=True)
                with closing(sqlite3.connect(cache_path)) as connection:
                    create_schema(connection)
                    node_count, link_count = import_network(connection, network_path, args.network_crs)
                loaded_network_path = network_path
            print(f"Importing {events_path} -> {output_path}...", flush=True)
            temporary_db = temporary_directory / "scenario.sqlite"
            temporary_diagnostics = temporary_directory / "diagnostics.jsonl"
            with closing(sqlite3.connect(temporary_db)) as connection:
                with closing(sqlite3.connect(cache_path)) as network_connection:
                    network_connection.backup(connection)
                connection.execute("PRAGMA foreign_keys = ON")
                with open(temporary_diagnostics, "w", encoding="utf-8") as diagnostics:
                    scanned, imported, skipped = import_events(connection, events_path, args.limit_events,
                                                               args.batch_size, diagnostics)
                print("  Building event indexes and validating database...", flush=True)
                connection.executescript("""
                    CREATE INDEX events_time ON events(time, event_id);
                    CREATE INDEX events_vehicle_time ON events(vehicle_id, time, event_id);
                """)
                if connection.execute("PRAGMA foreign_key_check").fetchone():
                    raise ValueError("Imported database has invalid references")
                if connection.execute("PRAGMA quick_check").fetchone() != ("ok",):
                    raise ValueError("Imported database failed SQLite integrity check")
                if connection.execute("SELECT count(*) FROM events").fetchone()[0] != imported:
                    raise ValueError("Imported event count does not match stored rows")
                connection.commit()
            # Availability can change after the initial check.
            _check_output_available(output_path)
            print(f"  Publishing {output_path}...", flush=True)
            _publish_scenario(temporary_db, temporary_diagnostics, output_path)
            print(f"Wrote {imported:,} events, {node_count:,} nodes and {link_count:,} links to {output_path}. "
                  f"Scanned {scanned:,} events; skipped {skipped:,}.", flush=True)


# Private parsing helpers.
def _convert_network_coordinates(connection, source_crs):
    network_columns = {row[1] for row in connection.execute("PRAGMA table_info(network)")}
    if "coordinateReferenceSystem" in network_columns and not source_crs:
        declarations = {row[0].strip() for row in connection.execute(
            "SELECT coordinateReferenceSystem FROM network WHERE record_type IN ('network','nodes')")
            if row[0] and row[0].strip()}
        if len(declarations) > 1:
            raise ValueError("Conflicting source CRS declarations; specify --network-crs")
        source_crs = next(iter(declarations), None)
    crs = CRS.from_user_input(source_crs) if source_crs else None
    projected = Transformer.from_crs(crs.to_3d(), "EPSG:4978", always_xy=True) if crs else None
    geographic = Transformer.from_crs("EPSG:4979", "EPSG:4978", always_xy=True)
    columns = {row[1] for row in connection.execute("PRAGMA table_info(nodes)")}
    lon = '"lon"' if "lon" in columns else "NULL"
    lat = '"lat"' if "lat" in columns else "NULL"
    # Keyset batches avoid updating coordinates under an active read cursor.
    last_id = ""
    converted = 0
    last_report = time.monotonic()
    print("  Converting node coordinates to ECEF (EPSG:4978)...", flush=True)
    while True:
        rows = connection.execute(
            f"SELECT id,x,y,z,{lon},{lat} FROM nodes WHERE id>? ORDER BY id LIMIT 50000",
            (last_id,)).fetchall()
        if not rows:
            break
        updates = []
        for node_id, x, y, z, longitude, latitude in rows:
            if longitude is not None and latitude is not None:
                transformer = geographic
                x, y = float(longitude), float(latitude)
            else:
                if projected is None:
                    raise ValueError(f"Node {node_id!r}: missing source CRS; specify --network-crs (e.g. EPSG:3006)")
                if crs.is_geocentric and z is None:
                    raise ValueError(f"Node {node_id!r}: geocentric source coordinates require z")
                transformer = projected
                x, y = float(x), float(y)
            # For a 2D CRS, z is ellipsoid height in metres; absent height is zero.
            # A vertical datum cannot be inferred from an elevation value alone.
            point = transformer.transform(x, y, float(z) if z is not None else 0.0, errcheck=True)
            if not all(math.isfinite(value) for value in point):
                raise ValueError(f"Node {node_id!r}: non-finite ECEF coordinates")
            updates.append((*map(repr, point), node_id))
        connection.executemany("UPDATE nodes SET x=?,y=?,z=? WHERE id=?", updates)
        last_id = rows[-1][0]
        converted += len(rows)
        now = time.monotonic()
        if now - last_report >= 2:
            print(f"  ECEF: {converted:,} nodes converted", flush=True)
            last_report = now
    # CRS metadata describes stored coordinates, not the replaced source x/y.
    if "coordinateReferenceSystem" not in network_columns:
        connection.execute("ALTER TABLE network ADD COLUMN coordinateReferenceSystem TEXT")
    connection.execute("UPDATE network SET coordinateReferenceSystem='EPSG:4978' "
                       "WHERE record_type='network' OR coordinateReferenceSystem IS NOT NULL")


def _local_name(name):
    return name.rsplit("}", 1)[-1]


def _qualified_name(reference_name, local_name):
    return reference_name.rsplit("}", 1)[0] + "}" + local_name if "}" in reference_name else local_name


def _finite_number(value, description):
    try:
        number = float(value)
    except (ValueError, TypeError) as exc:
        raise ValueError(f"{description} must be a finite number: {value!r}") from exc
    if not math.isfinite(number):
        raise ValueError(f"{description} must be a finite number: {value!r}")
    return number


def _quote_identifier(name):
    return '"' + name.replace('"', '""') + '"'


def _check_output_available(output_path):
    """Fail before parsing XML if an existing destination cannot be replaced."""
    if any(Path(str(output_path) + suffix).exists() for suffix in ("-wal", "-shm", "-journal")):
        raise RuntimeError(f"Could not replace {output_path}: close its SQLite users and recover its journal first")
    for path in (output_path, output_path.with_suffix(".import.jsonl")):
        if not path.exists():
            continue
        try:
            if not path.is_file():
                raise OSError("Destination is not a regular file")
            if os.name == "nt":
                # SQLite's idle Windows handles can prevent replacement even
                # without a transaction. Probe exclusive write/delete access.
                import ctypes
                from ctypes import wintypes
                kernel = ctypes.WinDLL("kernel32", use_last_error=True)
                kernel.CreateFileW.argtypes = (wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD,
                                              wintypes.LPVOID, wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE)
                kernel.CreateFileW.restype = wintypes.HANDLE
                kernel.CloseHandle.argtypes = (wintypes.HANDLE,)
                kernel.CloseHandle.restype = wintypes.BOOL
                handle = kernel.CreateFileW(str(path), 0xC0010000, 0, None, 3, 0, None)
                if handle == wintypes.HANDLE(-1).value:
                    raise ctypes.WinError(ctypes.get_last_error())
                kernel.CloseHandle(handle)
            elif path == output_path:
                with closing(sqlite3.connect(path.as_uri() + "?mode=rw", uri=True, timeout=0)) as connection:
                    connection.execute("BEGIN EXCLUSIVE")
                    connection.rollback()
            else:
                with open(path, "r+b"):
                    pass
        except (OSError, sqlite3.Error) as exc:
            raise RuntimeError(f"Could not replace {path}. Close programs using this database or its diagnostics.") from exc


def _publish_scenario(temporary_db, temporary_diagnostics, output_path):
    """Publish the database last; a failed replacement retains the old diagnostics too."""
    diagnostics_path = output_path.with_suffix(".import.jsonl")
    backup_path = temporary_diagnostics.with_name("previous-diagnostics.jsonl")
    previous_diagnostics = diagnostics_path.exists()
    diagnostics_published = False
    try:
        if previous_diagnostics:
            shutil.copyfile(diagnostics_path, backup_path)
        os.replace(temporary_diagnostics, diagnostics_path)
        diagnostics_published = True
        os.replace(temporary_db, output_path)
    except OSError as exc:
        if diagnostics_published:
            if previous_diagnostics:
                os.replace(backup_path, diagnostics_path)
            else:
                diagnostics_path.unlink()
        raise RuntimeError(f"Could not replace {output_path}. Close programs using this database or its diagnostics.") from exc


if __name__ == "__main__":
    main()
