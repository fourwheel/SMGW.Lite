# Plan: Plausibilitätsschutz für 1.8.0 / 2.8.0 (REST-API und Speicherpfad)

Stand 13.12.26. Branch `feature/rest-plausibility-guard`, abgezweigt von
`feature/1.6.0-config-store` (b9aebf7). **Erst nach dem Rollout von 1.6.0
umsetzen**, damit der 1.6.0-Test auf N41/WP1 sauber bleibt. Bisher nur diese
Notiz, noch kein Code.

## Warum

Ein Kunde liest AB4 (EFR-Zähler) über die REST-API (`/showLastMeterValue`) in
Home Assistant ein. Am 09.12.26 gegen 15 Uhr zeigte sein Energie-Dashboard
eine Stunde mit **+503.319 kWh** Stromnutzung.

Die Firmware hat keinen Schutz gegen einzelne falsch gelesene Zählerstände:

- Der Parser übernimmt jeden gelesenen 1.8.0-Wert > 0 sofort in
  `LastMeterValue` ([src/telegram.cpp](../src/telegram.cpp), SML und IEC).
  Ein kleinerer Wert als der vorige wird nur geloggt (1208).
- Der frühere Schutz (Log 1207, Juni 2026, Commit `8a2a3f0`) hat kleinere
  Werte verworfen. Er wurde in **1.2.6** wieder ausgebaut (`f597d4e`), weil
  ein einmal falsch gelesener zu *hoher* Wert danach alle richtigen
  Telegramme für immer blockiert hätte.
- Das Backend lehnt solche Werte ab (`meter_rollback`,
  `power_out_of_range`), aber nur für 1.8.0. **2.8.0 prüft es gar nicht**,
  und die REST-API geht nicht über das Backend.

Die bekannte Ursache (valTime-Bug, alle 18 h 12 min) behebt 1.6.0-t14. Dieser
Schutz ist für alles, was danach noch falsch gelesen wird: Störungen auf der
optischen Schnittstelle, Zähler mit anderem Telegrammaufbau, künftige
Parser-Fehler.

## Welches Fehlerbild vermieden wird

1. **Rücksprung:** Ein Telegramm wird falsch gelesen, 1.8.0 ist plötzlich
   viel kleiner (Beispiel AB4: 3 oder 30 statt 55.688.246). Home Assistant
   (`state_class: total_increasing`) hält das für einen Zähler-Reset. Mit dem
   nächsten richtigen Wert zählt es den ganzen Zählerstand als Verbrauch der
   Stunde.
2. **Sprung nach oben:** 1.8.0 oder 2.8.0 ist kurz absurd hoch (Beispiel AB4:
   2.147.483.648, also 0x80000000). Home Assistant zeigt sofort eine Spitze;
   beim Zurückfallen folgt der Reset aus 1.
3. **Am Backend:** solche 2.8.0-Werte landen ungeprüft in `sml_v1`. Am 12./13.12.
   kamen so Einträge mit 2.8.0 = 2.147.483.648 von AB4, TE6 und TA4 in die
   Datenbank. Das lag damals an einer Backend-Änderung, die inzwischen
   zurückgenommen ist (`b9aebf7`).

## Lösung

Eine gemeinsame Prüffunktion für SML und IEC, aufgerufen direkt vor
`MeterValue_setLast()` im Parser. Weil REST-API, Webseite und Speicherpfad
denselben Wert lesen, gilt der Schutz für alle drei.

1. **Rücksprung mit Bestätigung:** Ist 1.8.0 oder 2.8.0 kleiner als der
   zuletzt übernommene Wert, wird der neue Wert nicht sofort übernommen,
   sondern als Kandidat gemerkt. Bleibt der Kandidat ungefähr **30 s** lang
   (mehrere Telegramme hintereinander) bestehen, wird er übernommen. Das ist
   dann ein echter Zählertausch oder der vorige Wert war falsch. Bis dahin
   bleibt der alte Wert stehen.
2. **Sprung nach oben mit Bestätigung:** Gleiches Verfahren, wenn der Anstieg
   seit dem zuletzt übernommenen Wert einer Leistung von mehr als etwa
   **50 kW** entspricht. Die Leistung wird über die Zeit seit der letzten
   *Änderung* gerechnet, nicht pro Telegramm (siehe Kosten, Punkt 3).
3. Neuer Log-Code beim Verwerfen und beim späten Übernehmen (z.B. 1209/1210),
   1208 entfällt dann für diesen Fall.
4. Ohne Vergleichswert (nach dem Start) wird der erste Wert ungeprüft
   übernommen, wie heute.

Damit ist das Problem von 1.2.6 gelöst: Ein falscher Wert kann höchstens
30 s blockieren, nicht für immer.

## Kosten und Risiken

1. **Code:** etwa 30–40 Zeilen in `telegram.cpp` plus Log-Texte, ein paar
   Byte RAM für den Kandidaten. Flash etwa 1 KB; das C3-Image muss unter dem
   alten App-Slot (1.310.720 B) bleiben, Stand t19: 22,2 KB Luft.
2. **Echte Werte kommen bis zu 30 s später an,** wenn sie wie ein Fehler
   aussehen: Zählertausch, Zähler auf null gesetzt, ein PIN-Zähler, der nach
   der Entsperrung zum ersten Mal die volle Auflösung zeigt. Ein TAF7-Wert in
   diesem Fenster wird mit dem alten Stand gespeichert.
3. **Zähler ohne PIN** liefern 1.8.0 oft nur in ganzen kWh. Ein Schritt von
   1 kWh zwischen zwei Telegrammen 1 s auseinander wäre rechnerisch 3,6 MW.
   Deshalb muss die Leistungsgrenze über die Zeit seit der letzten Änderung
   rechnen, sonst wird jeder normale Schritt zurückgehalten. Das muss vor dem
   Rollout an einem PIN-losen Zähler getestet werden (z.B. TA0/TE0-Typ, ISK
   gesperrt).
4. **Grenzwert 50 kW** ist für Haushalte großzügig. Für Gewerbe mit mehr
   Anschlussleistung wäre er zu klein; dann kommen deren Werte nur nach 30 s
   Bestätigung durch. Nicht konfigurierbar machen, solange es kein Gerät
   betrifft (einfach halten).
5. **Nicht abgedeckt:** "Get Meter Value from other SMGWLite Client"
   ([src/telegram.cpp](../src/telegram.cpp), Abruf vom anderen Gerät) und der
   Thermometer-Modus (`sensors.cpp`) setzen `LastMeterValue` an anderer Stelle.
   Der erste übernimmt die Werte des anderen Geräts, das selbst geprüft hat;
   der zweite ändert 1.8.0 nicht.
6. **Test:** mit einem Gerät am echten Zähler (Rücksprung und Sprung lassen
   sich nur schwer provozieren); notfalls ein Test-Build, der jedes 100.
   Telegramm verfälscht.

## Offene Entscheidungen

- 30 s als Bestätigungszeit und 50 kW als Grenze übernehmen?
- Soll das Backend zusätzlich 2.8.0 prüfen (Rücksprung, Leistung)? Das würde
  auch Geräte mit alter Firmware abdecken.
