LZMA SDK 23.01 (7-zip.org), the decoder half only: 7z container parsing (7zArcIn/7zDec), LZMA/LZMA2/PPMd/BCJ/BCJ2/
Delta decoders, CRC and the file/look-ahead streams. Public domain (LZMA-SDK.txt). Used by core/sevenzip.c for the
manager's 7z import. Compiled with -DZ7_ST (no threads) -DZ7_PPMD_SUPPORT and warnings off (build.sh). Do not edit;
replace the files wholesale when updating the SDK.
