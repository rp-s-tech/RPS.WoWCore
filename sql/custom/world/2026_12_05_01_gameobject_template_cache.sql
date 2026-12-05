-- World settings: clients must forget the gameobject templates they cached before this release.
-- The core now reports "empty" Generic templates as Goober (clickable decor, ViewerDependentValues.h),
-- and the collection proxy 1500021 is new. A new cache_id makes every client drop its template cache
-- (Cache/WDB/<locale>/gameobjectcache.wdb) and ask again. Runs once per database through `updates`.

UPDATE `version` SET `cache_id` = `cache_id` + 1;
