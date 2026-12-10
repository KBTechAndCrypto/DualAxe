# DualAxe – AxeOS mit Dual-Pool-Mining

**DualAxe** ist ein inoffizieller Fork von [bitaxeorg/ESP-Miner](https://github.com/bitaxeorg/ESP-Miner) (AxeOS) **v2.15.4**. Er ergänzt **Dual-Pool-Mining** (der Miner arbeitet gleichzeitig für zwei Stratum-Pools und teilt die Arbeit in einem einstellbaren Verhältnis auf) und ein **überarbeitetes Dashboard**.

> **Änderungshinweis (GPL-3.0, Abschnitt 5):** Dieses Programm wurde im Dezember 2026 von KBTechAndCrypto verändert, Basis ist bitaxeorg/ESP-Miner v2.15.4. Alle geänderten und neuen Dateien stehen in [CHANGES_DualAxe.md](CHANGES_DualAxe.md). Die Lizenz bleibt GNU GPL v3.0, siehe [LICENSE](LICENSE). Kein offizielles Projekt von bitaxeorg / OSMU.

## Funktionen

- **Mining Mode** auf der Seite *Pool*: *Single Pool* (unverändertes AxeOS) oder *Dual Pool*.
- **Pool A / Pool B** werden aus den eingerichteten Pools gewählt.
- **Balance-Regler** legt den Anteil für Pool A fest, Pool B bekommt den Rest (z. B. 90 % / 10 %).
- Jeder Pool hat eine eigene Verbindung. Jeder Job merkt sich seinen Pool, jeder Share geht an den Pool, der die Arbeit geliefert hat.
- Fällt ein Pool aus oder liefert keine Arbeit, arbeitet der Miner mit dem anderen weiter. Das Dashboard zeigt den *tatsächlichen* Anteil neben dem eingestellten.
- Im Dual-Modus zeigt das Dashboard eine Zeile pro Pool mit Pool-Karte und Block-Header-Karte (A und B).
- API: `/api/system/info` liefert zusätzlich `dualPool`, `poolBalance`, `isDualPoolActive`, `asicDifficulty` und `poolStats[]`.

## Überarbeitetes Dashboard

Das Dashboard wurde mit **fester Anordnung** im AxeOS-Look neu aufgebaut (Farben, Schriften und Karten bleiben gleich):

- **Feste Anordnung** statt frei verschiebbarer Kacheln; alles passt auf einen 1920×1080-Bildschirm ohne Scrollen, auch im Dual-Modus.
- **Obere Reihe:** Hashrate, Effizienz, Shares, Best Difficulty, System.
- **Diagramm** in der Mitte: Hashrate links, Temperaturen rechts.
- **Hardware-Spalte** rechts mit schmalen Balken: Leistung (skaliert auf das Leistungslimit des Geräts), Eingangsspannung (Marke bei Nennspannung, roter Bereich unter dem Unterspannungs-Limit), ASIC-Frequenz und -Spannung, Temperaturen (orange ab 70 °C, rot ab 73 °C, Marke für die Lüfter-Zieltemperatur), Lüfter, Hashrate-Register eingeklappt.
- **Unten:** Pool- und Block-Header-Karten; im Dual-Modus eine Zeile pro Pool.
- **Tablet und Handy:** zwei Spalten bzw. eine Spalte.

## Screenshots

| Dashboard Dual-Pool | Dashboard Single-Pool |
|---|---|
| ![Dashboard Dual](doc/dualaxe/Dashboard_Dual.png) | ![Dashboard Single](doc/dualaxe/Dashboard_Single.png) |

| Pool-Seite Dual-Pool | Pool-Seite Single-Pool |
|---|---|
| ![Pool Dual](doc/dualaxe/Pool_Dual.png) | ![Pool Single](doc/dualaxe/Pool_Single.png) |

## Einschränkungen

- Im Dual-Modus **nur Stratum V1**.
- Im Dual-Modus **kein Fallback-Pool**.
- Jeder Pool bekommt nur seinen Anteil der Hashrate.
- **Nur auf einem Bitaxe Gamma 602 (BM1370) getestet.** Nutzung auf eigene Gefahr.

## Installation

- **Update:** `esp-miner.bin` unter [Releases](https://github.com/KBTechAndCrypto/DualAxe/releases) herunterladen und in AxeOS unter *Update* hochladen. Die Weboberfläche steckt in `esp-miner.bin`. Einstellungen bleiben erhalten.
- **Zurück zum offiziellen AxeOS:** die offizielle `esp-miner.bin` genauso hochladen.
- **Selbst bauen:** wie bei Upstream (ESP-IDF 6.0.2, `idf.py build`), Branch `dualaxe`.

Weitere Details (API, Bitaxetool, mDNS): siehe [readme.md](readme.md).
