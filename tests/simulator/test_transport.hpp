#pragma once

static sqlite3*
_test_transport_database();
static const char* transport_fixture =
    "CREATE TABLE nodes(id TEXT PRIMARY KEY,x TEXT,y TEXT,z TEXT);"
    "INSERT INTO nodes VALUES('9007199254740993','6378137.0','0','0'),('b','6378136.999','100','10');"
    "CREATE TABLE links(id TEXT PRIMARY KEY,\"from\" TEXT,\"to\" TEXT,length TEXT,freespeed TEXT,origid TEXT);"
    "INSERT INTO links VALUES('road','9007199254740993','b','100','1.0e1','00042');"
    "CREATE TABLE network(record_type TEXT PRIMARY KEY,coordinateReferenceSystem TEXT,capperiod TEXT);"
    "INSERT INTO network VALUES('network','EPSG:4978',NULL),('links',NULL,'01:00:00');"
    "CREATE TABLE events(event_id INTEGER PRIMARY KEY,time REAL,event_type TEXT,vehicle_id TEXT,link_id TEXT,"
    "relative_position REAL,person_id TEXT);"
    "INSERT INTO events VALUES(1,8,'entered link','7','road',0,NULL),"
    "(2,9,'PersonEntersVehicle','7',NULL,NULL,'person'),"
    "(3,10,'custom',NULL,NULL,NULL,NULL),"
    "(4,10,'vehicle leaves traffic','7','road',1,NULL),"
    "(5,11,'entered link','7_bicycle','road',NULL,NULL),"
    "(6,12,'actstart',NULL,NULL,NULL,'person');";
