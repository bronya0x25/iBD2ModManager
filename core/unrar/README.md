UnRAR 7.3.2 source (rarlab.com), unmodified, used as a library (-DRARDLL -DSILENT) by core/rar.cpp for the manager's
RAR import. Licence: license.txt — free to use for extracting RAR archives; it may not be used to build a RAR-compatible
archiver. Only the files listed in SOURCES.txt are compiled (the others are #included by them); build.sh compiles them
with clang++ -std=c++11, warnings off. Replace the files wholesale when updating.

The licence's own terms of use, which it asks every package using the source to carry:

> UnRAR source code may be used in any software to handle RAR archives without limitations free of charge, but cannot
> be used to develop RAR (WinRAR) compatible archiver and to re-create RAR compression algorithm, which is proprietary.
> Distribution of modified UnRAR source code in separate form or as a part of other software is permitted, provided
> that full text of this paragraph, starting from "UnRAR source code" words, is included in license, or in
> documentation if license is not available, and in source code comments of resulting package.
