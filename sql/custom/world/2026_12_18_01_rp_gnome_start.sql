-- The RP spawn skips decontamination. Leave the actual Gnomeregan effects intact.
DELETE FROM `playercreateinfo_cast_spell`
WHERE `raceMask` = 64 AND `classMask` IN (1, 4, 8, 16, 128, 256, 512)
  AND `createMode` = 0 AND `spell` = 80653;
