-- The RP spawn skips the Deathknell awakening. Only omit its normal first-login stun.
DELETE FROM `playercreateinfo_cast_spell`
WHERE `raceMask` = 16 AND `classMask` = 925 AND `createMode` = 0 AND `spell` = 73523;
