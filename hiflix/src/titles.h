// Dateinamen auswerten - dieselben Regeln wie in PigFlix (CloudLibraryService),
// damit beide Apps dieselben TMDB-Treffer bekommen.
#pragma once

#include <cstdint>
#include <string>

namespace titles {

bool is_video(const std::string &name);
// "Heat.1995.German.DL.1080p.BluRay.x264-RAiST" -> "Heat"
std::string clean(const std::string &name);
// Jahr aus dem Ordnernamen ("" wenn keins)
std::string year(const std::string &name);
// Folgennummer (S01E05 -> 5, "Folge 12" -> 12), -1 wenn unbekannt
int episode(const std::string &name);
// Staffelnummer aus "Staffel 2" / "Season 02" / "S02", -1 wenn unbekannt
int season(const std::string &name);
// "1080p · x265 · DTS" aus dem Dateinamen
std::string tags(const std::string &name);
// Dateigröße lesbar ("4,2 GB")
std::string size_text(int64_t bytes);
// Dauer "1 Std. 52 Min." bzw. "48 Min."
std::string duration_text(double seconds);
// Zeit "1:02:03" bzw. "12:03"
std::string clock_text(double seconds);

}  // namespace titles
