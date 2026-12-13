// Gemeinsame Netzwerk-Hilfen: ein HTTP-Client je Thread (Keep-Alive) und
// ein Arbeits-Pool mit genug Stack für TLS auf der PS4.
#pragma once

#include "http.h"
#include "jobs.h"

namespace net {

http::Client &client();  // für den aufrufenden Thread
jobs::Pool &pool();      // allgemeine Netzwerkarbeit (Scan, TMDB)
jobs::Pool &images();    // Bilder laden (sichtbare zuerst)

}  // namespace net
