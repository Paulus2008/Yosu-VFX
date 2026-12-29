#include "SoundCatalog.h"

#include "backend/Files/ProgramFiles.h"

#include <QFileInfo>

#include <algorithm>
#include <cstring>

namespace {

// The length of a track of `bars` bars of 4/4.
constexpr float barsAt(int tempo, int bars) { return 240.0F * static_cast<float>(bars) / static_cast<float>(tempo); }

} // namespace

const std::array<CatalogSound, SoundCount> SoundCatalog{{
    {SoundGroup::Thriller, "Dark Tension Drone", "suspense/dark_tension_drone", 2, 10.0F, false, 0, "Dark, grating drone for a growing threat", "Dunkler, reibender Dauerton für wachsende Bedrohung"},
    {SoundGroup::Thriller, "Heartbeat Sub Pulse", "suspense/heartbeat_sub_pulse", 1, 4.0F, false, 0, "Heartbeat as a deep sub pulse", "Herzschlag als tiefer Sub-Puls"},
    {SoundGroup::Thriller, "Creeping Low Rumble", "suspense/creeping_low_rumble", 2, 8.0F, false, 0, "Creeping rumble that comes closer", "Schleichendes Grollen, das näher kommt"},
    {SoundGroup::Thriller, "Eerie Sub Drop", "suspense/eerie_sub_drop", 1, 5.0F, false, 0, "Eerie drop of the bass", "Unheimlicher Bass-Abfall"},
    {SoundGroup::Transition, "Cinema Deep Boom", "impact/cinema_deep_boom", 1, 4.0F, false, 0, "Deep cinema hit for cuts and titles", "Tiefer Kino-Schlag für Schnitte und Titel"},
    {SoundGroup::Destruction, "Heavy Metal Slam", "impact/heavy_metal_slam", 1, 3.0F, false, 0, "A heavy metal plate slams down", "Schwere Metallplatte schlägt auf"},
    {SoundGroup::Transition, "808 Sub Punch", "impact/808_sub_punch", 1, 2.0F, false, 0, "Short, dry 808 bass punch", "Kurzer, trockener 808-Bass-Schlag"},
    {SoundGroup::Destruction, "Shockwave Sub Drop", "impact/shockwave_sub_drop", 1, 4.0F, false, 0, "Shockwave with a falling sub", "Druckwelle mit fallendem Sub"},
    {SoundGroup::Transition, "Trailer Brass Sub Swell", "hero/trailer_brass_sub_swell", 2, 5.0F, false, 0, "Brass and sub swell up to the cut", "Blechbläser und Sub schwellen bis zum Schnitt an"},
    {SoundGroup::Transition, "Heroic Warm Low-End", "hero/heroic_warm_low_end", 2, 8.0F, false, 0, "Warm, heroic low-end foundation", "Warmes, heldenhaftes Bassfundament"},
    {SoundGroup::Transition, "Grand Finale Boom", "hero/grand_finale_boom", 2, 6.0F, false, 0, "Final hit with a chord that rings out", "Finaler Schlag mit ausklingendem Akkord"},
    {SoundGroup::Transition, "Majestic Sub Sustain", "hero/majestic_sub_sustain", 1, 8.0F, false, 0, "Majestic sustained sub tone", "Majestätischer gehaltener Sub-Ton"},
    {SoundGroup::Transition, "Tension Sub Riser (4s)", "riser/tension_sub_riser_4s", 1, 4.0F, false, 0, "Rising sub pulse that builds tension", "Steigender Sub-Puls, der Spannung aufbaut"},
    {SoundGroup::Transition, "Action Pitch & Sub Riser (6s)", "riser/action_pitch_sub_riser_6s", 2, 6.0F, false, 0, "Rising tone with sub for action", "Ansteigender Ton mit Sub für Action"},
    {SoundGroup::Transition, "Reversed Impact Riser (3s)", "riser/reversed_impact_riser_3s", 2, 3.0F, false, 0, "Reversed impact that pulls you in", "Rückwärts laufender Einschlag als Sog"},
    {SoundGroup::Transition, "Whoosh-to-Sub Hit", "riser/whoosh_to_sub_hit", 2, 4.0F, false, 0, "Rush of air that ends in a sub hit", "Luftzug, der in einen Sub-Schlag mündet"},
    {SoundGroup::Transition, "Abyss Sub Drop", "impact/abyss_sub_drop", 1, 6.0F, false, 0, "Very deep fall down to the edge of hearing", "Sehr tiefer Fall bis an die Hörgrenze"},
    {SoundGroup::Transition, "Double Cinema Hit", "impact/double_cinema_hit", 2, 4.0F, false, 0, "Two cinema hits in quick succession", "Zwei Kino-Schläge dicht hintereinander"},
    {SoundGroup::Destruction, "Debris Impact", "impact/debris_impact", 2, 4.0F, false, 0, "Impact with debris falling after it", "Einschlag mit nachfallenden Trümmern"},
    {SoundGroup::Transition, "Fast Whoosh", "riser/fast_whoosh", 2, 1.0F, false, 0, "Fast rush of air for pans and cuts", "Schneller Luftzug für Schwenks und Schnitte"},
    {SoundGroup::Transition, "Heavy Fly-By", "riser/heavy_fly_by", 2, 2.5F, false, 0, "Heavy fly-by from left to right", "Schwerer Vorbeiflug von links nach rechts"},
    {SoundGroup::Transition, "Airy Transition Sweep", "riser/airy_transition_sweep", 2, 2.0F, false, 0, "Airy, bright transition", "Luftiger, heller Übergang"},
    {SoundGroup::Transition, "Noise Riser (8s)", "riser/noise_riser_8s", 2, 8.0F, false, 0, "Long rising noise up to the cut", "Lang ansteigendes Rauschen bis zum Schnitt"},
    {SoundGroup::Transition, "Deep Braam", "braam/deep_braam", 2, 6.0F, false, 0, "Deep brass signal from the trailer", "Tiefes Blechbläser-Signal aus dem Trailer"},
    {SoundGroup::Transition, "Horn Impact", "braam/horn_impact", 2, 4.0F, false, 0, "Horn blast with a hit", "Hornstoß mit Schlag"},
    {SoundGroup::Transition, "Distorted Braam", "braam/distorted_braam", 2, 5.0F, false, 0, "Distorted, rough brass signal", "Verzerrtes, raues Blechbläser-Signal"},
    {SoundGroup::Transition, "Rising Horn Call", "braam/rising_horn_call", 2, 5.0F, false, 0, "Rising horn call", "Aufsteigender Hornruf"},
    {SoundGroup::Documentary, "Soft Click", "interface/soft_click", 1, 0.15F, false, 0, "Soft click for controls", "Weicher Klick für Bedienelemente"},
    {SoundGroup::SciFi, "Data Blip", "interface/data_blip", 1, 0.25F, false, 0, "Short data beep", "Kurzer Daten-Piepton"},
    {SoundGroup::Documentary, "Confirm", "interface/confirm", 2, 0.6F, false, 0, "Two-tone confirmation signal", "Zweitöniges Bestätigungssignal"},
    {SoundGroup::SciFi, "HUD Text Ticks", "interface/hud_text_ticks", 2, 1.5F, false, 0, "Ticking of letters that appear in the HUD", "Ticken von Buchstaben, die im HUD erscheinen"},
    {SoundGroup::Transition, "Digital Glitch", "interface/digital_glitch", 2, 0.8F, false, 0, "Digital picture glitch", "Digitale Bildstörung"},
    {SoundGroup::Transition, "Glitch Stutter Hit", "interface/glitch_stutter_hit", 2, 1.2F, false, 0, "Stuttering hit that gets faster and faster", "Stotternder, immer schnellerer Schlag"},
    {SoundGroup::SciFi, "Hologram On", "interface/hologram_on", 2, 1.6F, false, 0, "A hologram switches on", "Ein Hologramm schaltet sich ein"},
    {SoundGroup::Transition, "Tape Stop", "interface/tape_stop", 2, 1.0F, false, 0, "A tape slows down to a standstill", "Tonband bremst bis zum Stillstand"},
    {SoundGroup::Nature, "Steady Rain", "foley/steady_rain", 2, 12.0F, true, 0, "Even, steady rain", "Gleichmäßiger Landregen"},
    {SoundGroup::Nature, "Rain on a Window", "foley/rain_on_a_window", 2, 12.0F, true, 0, "Raindrops on the window pane", "Regentropfen an der Fensterscheibe"},
    {SoundGroup::Nature, "Open Field Wind", "foley/open_field_wind", 2, 12.0F, true, 0, "Wind over an open field", "Wind über offenem Feld"},
    {SoundGroup::Nature, "Howling Wind", "foley/howling_wind", 2, 12.0F, true, 0, "Howling wind around the house", "Heulender Wind ums Haus"},
    {SoundGroup::Nature, "Quiet Room Tone", "foley/quiet_room_tone", 2, 10.0F, true, 0, "Quiet room tone of a silent room", "Leiser Raumton eines stillen Zimmers"},
    {SoundGroup::Nature, "Server Room", "foley/server_room", 2, 10.0F, true, 0, "Fans and hum of a server room", "Lüfter und Brummen eines Serverraums"},
    {SoundGroup::Nature, "Distant City", "foley/distant_city", 2, 12.0F, true, 0, "Distant traffic of a city", "Ferner Verkehr einer Stadt"},
    {SoundGroup::Documentary, "Vinyl Crackle", "foley/vinyl_crackle", 2, 10.0F, true, 0, "Crackle of an old record", "Knistern einer alten Schallplatte"},
    {SoundGroup::Documentary, "Film Projector", "foley/film_projector", 1, 6.0F, true, 0, "Rattle of a film projector", "Rattern eines Filmprojektors"},
    {SoundGroup::SciFi, "Deep Space Reactor Hum", "scifi/deep_space_reactor_hum", 2, 30.0F, true, 0, "Deep 45 Hz reactor hum for background ambience", "Tiefes 45-Hz-Reaktorbrummen für Hintergrund-Atmos"},
    {SoundGroup::SciFi, "Hyperdrive Jump Charge & Snap", "scifi/hyperdrive_jump_charge_snap", 2, 4.5F, false, 0, "3.5 s charge-up + 0.2 s silence + 0.8 s vacuum snap", "3.5s Hochfahren + 0.2s Stille + 0.8s Vakuum-Abriss"},
    {SoundGroup::SciFi, "Starfighter Doppler Fly-By", "scifi/starfighter_doppler_fly_by", 2, 3.5F, false, 0, "Fast fly-by with pitch shift (1.7 s in, 1.8 s out)", "Schneller Vorbeiflug mit Pitch-Shift (1.7s rein, 1.8s raus)"},
    {SoundGroup::SciFi, "Plasma Cannon Blast", "scifi/plasma_cannon_blast", 2, 1.8F, false, 0, "0.1 s laser transient + 1.7 s deep sub tail", "0.1s Laser-Transient + 1.7s tiefer Sub-Nachhall"},
    {SoundGroup::SciFi, "Forcefield / Energy Shield Impact", "scifi/forcefield_energy_shield_impact", 2, 2.2F, false, 0, "Electric crackle + hollow bass thump", "Elektrisches Knistern + hohles Bass-Wummern"},
    {SoundGroup::SciFi, "Hologram Projector Flicker", "scifi/hologram_projector_flicker", 2, 8.0F, true, 0, "Fine digital whir and high-frequency glitch", "Feines digitales Sirren & Hochfrequenz-Glitch"},
    {SoundGroup::SciFi, "Cybernetic Servo & Mech Hydraulic", "scifi/cybernetic_servo_mech_hydraulic", 2, 1.4F, false, 0, "Heavy pneumatic hiss of a moving robot or mech", "Schweres pneumatisches Zischen bei Roboter-/Mech-Bewegung"},
    {SoundGroup::SciFi, "AI Voice / HUD Telemetry Beeps", "scifi/ai_voice_hud_telemetry_beeps", 2, 0.35F, false, 0, "Ultra-short, crystal-clear sonar and data clicks", "Ultrakurze, kristallklare Sonar- und Daten-Clicks"},
    {SoundGroup::SciFi, "EMP Shockwave", "scifi/emp_shockwave", 2, 4.0F, false, 0, "Sub sweep from 12 kHz to 25 Hz that wipes out everything", "Alles-auslöschender Sub-Sweep von 12 kHz auf 25 Hz"},
    {SoundGroup::SciFi, "Spaceship Hull Groan", "scifi/spaceship_hull_groan", 2, 6.5F, false, 0, "Slowly stretching titanium under pressure", "Langsam dehnendes Titan-Metall unter Druck"},
    {SoundGroup::SciFi, "Laser Beam Continuous Burn", "scifi/laser_beam_continuous_burn", 2, 10.0F, true, 0, "Aggressive, sawing plasma noise for continuous fire", "Aggressives, sägendes Plasmarauschen für Dauerfeuer"},
    {SoundGroup::SciFi, "Alien Biometric Pulse", "scifi/alien_biometric_pulse", 2, 12.0F, true, 0, "Organic, wet pulsing with a deep sub", "Organisches, feuchtes Pulsieren mit tiefem Sub"},
    {SoundGroup::SciFi, "Warp Core Breach Alarm", "scifi/warp_core_breach_alarm", 2, 8.0F, true, 0, "Echoing warning tone (one interval every 1.0 s)", "Hallender Warn-Ton (1 Intervall alle 1.0s)"},
    {SoundGroup::SciFi, "Gravity Well Distortion", "scifi/gravity_well_distortion", 2, 5.0F, false, 0, "Low-frequency slow-motion wobble", "Tieffrequentes Zeitlupen-Wobbeln"},
    {SoundGroup::SciFi, "Nanotech Swarm Buzz", "scifi/nanotech_swarm_buzz", 2, 15.0F, true, 0, "Thousands of metallic micro particles in 3D space", "Tausende metallische Mikro-Partikel im 3D-Raum"},
    {SoundGroup::SciFi, "Airlock Depressurization", "scifi/airlock_depressurization", 2, 3.2F, false, 0, "2.4 s hissing release of air + 0.8 s heavy locking", "2.4s zischender Luftablass + 0.8s schweres Verriegeln"},
    {SoundGroup::SciFi, "Ion Thruster Crackle", "scifi/ion_thruster_crackle", 2, 20.0F, true, 0, "Crackling blue engine flame", "Knisternde blaue Triebwerksflamme"},
    {SoundGroup::SciFi, "Satellite Telemetry Static", "scifi/satellite_telemetry_static", 2, 15.0F, true, 0, "Radio noise from orbit", "Funkrauschen aus dem Orbit"},
    {SoundGroup::SciFi, "Orbital Laser Strike", "scifi/orbital_laser_strike", 2, 6.0F, false, 0, "1.5 s beam from the sky + 4.5 s earthquake impact", "1.5s Himmelsstrahl + 4.5s Erdbeben-Einschlag"},
    {SoundGroup::SciFi, "Zero-G Floating Debris", "scifi/zero_g_floating_debris", 2, 4.0F, false, 0, "Dull, muffled collisions without airborne sound", "Dumpfe, gedämpfte Kollisionen ohne Luftschall"},
    {SoundGroup::Destruction, "3-Stage Mega Explosion", "destruction/3_stage_mega_explosion", 2, 7.5F, false, 0, "Plasma crack + fireball roar + long shockwave", "Plasma-Knall + Feuerball-Roar + lange Druckwelle"},
    {SoundGroup::Destruction, "Sub-Bass Earthquake Rumble", "destruction/sub_bass_earthquake_rumble", 2, 25.0F, true, 0, "25–40 Hz low bass made for the LFE channel", "25–40 Hz Tiefbass speziell für LFE-Kanal"},
    {SoundGroup::Destruction, "Concrete Viaduct Collapse", "destruction/concrete_viaduct_collapse", 2, 6.0F, false, 0, "Bursting reinforced concrete + falling blocks of rubble", "Berstender Stahlbeton + fallende Trümmerblöcke"},
    {SoundGroup::Destruction, "Glass Skyscraper Shatter", "destruction/glass_skyscraper_shatter", 2, 3.8F, false, 0, "0.3 s burst + 3.5 s trickling shards of glass", "0.3s Bersten + 3.5s rieselnde Glassplitter"},
    {SoundGroup::Destruction, "Voronoi Wood Splintering", "destruction/voronoi_wood_splintering", 2, 2.4F, false, 0, "Hard splintering of trees and beams", "Hartes Splittern von Bäumen und Balken"},
    {SoundGroup::Destruction, "Pyro Fireball Whoosh", "destruction/pyro_fireball_whoosh", 2, 2.8F, false, 0, "Rich surge of a flamethrower", "Satter Flammenwerfer-Schwall"},
    {SoundGroup::Destruction, "Crackling Embers & Ash", "destruction/crackling_embers_ash", 2, 30.0F, true, 0, "Fine crackle of embers for ceiling speakers (Ltf/Rtf)", "Feines Glutknistern für Deckenlautsprecher (Ltf/Rtf)"},
    {SoundGroup::Destruction, "14m Tsunami Wave Crash", "destruction/14m_tsunami_wave_crash", 2, 6.5F, false, 0, "Massive wall of water + 4.0 s of spray running out", "Massive Wasserwand + 4.0s Gischt-Auslauf"},
    {SoundGroup::Destruction, "Underwater Submerge Sweep", "destruction/underwater_submerge_sweep", 2, 3.0F, false, 0, "Muffled dive below the surface of the water", "Dumpfes Abtauchen unter die Wasseroberfläche"},
    {SoundGroup::Destruction, "Steel Cargo Container Slam", "destruction/steel_cargo_container_slam", 2, 2.5F, false, 0, "Hollow, metallic heavyweight impact", "Hohler, metallischer Schwergewicht-Aufprall"},
    {SoundGroup::Destruction, "MPM Sand & Gravel Avalanche", "destruction/mpm_sand_gravel_avalanche", 2, 9.0F, false, 0, "Trickling avalanche of stones and scree", "Rieselnde Stein- und Gerölllawine"},
    {SoundGroup::Destruction, "XPBD Steel Cable Tension", "destruction/xpbd_steel_cable_tension", 2, 5.5F, false, 0, "Singing steel cable under extreme tension", "Singendes, unter Extremspannung stehendes Stahlseil"},
    {SoundGroup::Destruction, "Cloth / Tarp Violent Rip", "destruction/cloth_tarp_violent_rip", 2, 1.2F, false, 0, "Whipping rip of heavy canvas", "Peitschendes Reißen von schwerem Segeltuch"},
    {SoundGroup::Destruction, "Thunderbolt Crack & Roll", "destruction/thunderbolt_crack_roll", 2, 8.5F, false, 0, "0.4 s direct lightning crack + 8.1 s long roll of thunder", "0.4s direkter Blitz-Crack + 8.1s langes Grollen"},
    {SoundGroup::Destruction, "Volcanic Lava Bubble & Hiss", "destruction/volcanic_lava_bubble_hiss", 2, 20.0F, true, 0, "Viscous bubbling + hissing steam", "Zähes Blubbern + zischender Dampf"},
    {SoundGroup::Destruction, "Bullet / Shrapnel Whiz-By", "destruction/bullet_shrapnel_whiz_by", 2, 0.7F, false, 0, "Ultra-fast ricochet right past the ear", "Ultraschneller Querschläger direkt am Ohr vorbei"},
    {SoundGroup::Destruction, "Car Crash / Metal Crumple", "destruction/car_crash_metal_crumple", 2, 3.4F, false, 0, "Buckling sheet metal + bursting headlights", "Verformendes Blech + berstende Scheinwerfer"},
    {SoundGroup::Destruction, "Avalanche Snow Roar", "destruction/avalanche_snow_roar", 2, 12.0F, false, 0, "Deep, pressing thunder of a snow slab", "Tiefer, drückender Schneebrett-Donner"},
    {SoundGroup::Destruction, "Heavy Wrecking Ball Swing", "destruction/heavy_wrecking_ball_swing", 2, 2.6F, false, 0, "Deep push of air from a 3-ton ball", "Tiefe Luftverdrängung einer 3-Tonnen-Kugel"},
    {SoundGroup::Destruction, "Spark Shower Short-Circuit", "destruction/spark_shower_short_circuit", 2, 1.6F, false, 0, "Aggressive bursts of electric sparks", "Aggressive Stromfunken-Salven"},
    {SoundGroup::Thriller, "Heartbeat Sub-Thump", "thriller/heartbeat_sub_thump", 2, 20.0F, true, 0, "Double heartbeat (slowly speeding up)", "Doppelter Herzschlag (langsam beschleunigend)"},
    {SoundGroup::Thriller, "Dissonant Violin Bow Scrape", "thriller/dissonant_violin_bow_scrape", 2, 3.2F, false, 0, "Cutting metal scrape on strings", "Schneidendes Metall-Kratzen auf Saiten"},
    {SoundGroup::Thriller, "Reverse Cymbal / Piano Suction", "thriller/reverse_cymbal_piano_suction", 2, 2.5F, false, 0, "Reversed pull that ends exactly on the frame of the cut", "Rückwärts-Sog exakt bis zum Schnitt-Frame"},
    {SoundGroup::Thriller, "Tinnitus High-Pitch Ring", "thriller/tinnitus_high_pitch_ring", 2, 6.0F, false, 0, "7 kHz ringing after a shock (slowly fading out)", "7-kHz-Fiepen nach Schockmoment (langsam ausblendend)"},
    {SoundGroup::Thriller, "Creaking Floorboard Behind", "thriller/creaking_floorboard_behind", 2, 1.5F, false, 0, "Quiet creak on the rear speakers (Lrs/Rrs)", "Leises Knarzen auf den hinteren Boxen (Lrs/Rrs)"},
    {SoundGroup::Thriller, "Heavy Breathing in Dark", "thriller/heavy_breathing_in_dark", 2, 15.0F, true, 0, "Intimate, close breathing at your neck", "Intimes, nahes Atmen im Nacken"},
    {SoundGroup::Thriller, "Clock Ticking Echo", "thriller/clock_ticking_echo", 2, 30.0F, true, 0, "Merciless ticking (one beat a second) with reverb", "Unbarmherziges Ticken (1 Schlag/Sek.) mit Hall"},
    {SoundGroup::Thriller, "Metal Cell Door Slam", "thriller/metal_cell_door_slam", 2, 2.8F, false, 0, "Cold, echoing slam of a prison door", "Kalter, hallender Gefängnistür-Schlag"},
    {SoundGroup::Thriller, "Knife / Blade Metallic Draw", "thriller/knife_blade_metallic_draw", 2, 1.1F, false, 0, "Sharp draw of a blade", "Scharfes Ziehen einer Klinge"},
    {SoundGroup::Thriller, "Whispering Voices (Panning)", "thriller/whispering_voices", 2, 6.0F, false, 0, "Whispering that wanders from left to right", "Flüstern, das von links nach rechts wandert"},
    {SoundGroup::Thriller, "Sub-Drop Dread Boom", "thriller/sub_drop_dread_boom", 2, 4.2F, false, 0, "Sudden bass drop at a reveal", "Plötzlicher Bass-Abfall bei einer Enthüllung"},
    {SoundGroup::Thriller, "Waterphone Eerie Resonance", "thriller/waterphone_eerie_resonance", 2, 5.5F, false, 0, "Classic instrument for horror and suspense", "Klassischer Grusel-/Spannungs-Klangkörper"},
    {SoundGroup::Thriller, "Static TV / Radio Interference", "thriller/static_tv_radio_interference", 2, 10.0F, true, 0, "Sudden noise of a broken station", "Plötzliches Rauschen eines kaputten Senders"},
    {SoundGroup::Thriller, "Distant Siren in Fog", "thriller/distant_siren_in_fog", 2, 18.0F, true, 0, "Distorted police siren in the night", "Verzerrte Polizeisirene in der Nacht"},
    {SoundGroup::Thriller, "Footsteps on Wet Asphalt", "thriller/footsteps_on_wet_asphalt", 2, 16.0F, true, 0, "Slow footsteps in a deserted alley", "Langsame Schritte in einer verlassenen Gasse"},
    {SoundGroup::Thriller, "Neon Sign Buzzing", "thriller/neon_sign_buzzing", 2, 20.0F, true, 0, "Flickering neon sign in the rain", "Flackernde Leuchtreklame im Regen"},
    {SoundGroup::Thriller, "Sudden Silence Vacuum", "thriller/sudden_silence_vacuum", 2, 0.25F, false, 0, "Short loss of pressure before the jump scare", "Kurzer Druck-Abriss vor dem Jump-Scare"},
    {SoundGroup::Thriller, "Chains Dragging on Concrete", "thriller/chains_dragging_on_concrete", 2, 7.0F, false, 0, "Heavy iron chains on stone", "Schwere Eisenketten auf Stein"},
    {SoundGroup::Thriller, "Glass Crack Hairline", "thriller/glass_crack_hairline", 2, 0.9F, false, 0, "Fine cracking of a pane that is about to break", "Feines Knacken einer reißenden Scheibe"},
    {SoundGroup::Thriller, "Deep Braam (Horror/Thriller)", "thriller/deep_braam", 2, 5.0F, false, 0, "Gloomy, distorted rumble of brass", "Düsteres, verzerrtes Blechbläser-Grollen"},
    {SoundGroup::Documentary, "Typewriter / Teletype Clatter", "documentary/typewriter_teletype_clatter", 2, 4.0F, true, 0, "Fast typing for case-file captions", "Schnelles Tippen für Akten-Einblendungen"},
    {SoundGroup::Documentary, "Paper / Map Unfold & Slide", "documentary/paper_map_unfold_slide", 2, 1.6F, false, 0, "Rustle of documents on a table", "Rascheln von Dokumenten auf einem Tisch"},
    {SoundGroup::Documentary, "Highlighter Marker Swipe", "documentary/highlighter_marker_swipe", 2, 0.8F, false, 0, "Felt pen that marks text", "Filzstift-Geräusch beim Markieren von Text"},
    {SoundGroup::Documentary, "Camera Shutter Click (DSLR)", "documentary/camera_shutter_click", 2, 0.3F, false, 0, "Crisp shutter for photo stills", "Scharfes Auslösen für Foto-Standbilder"},
    {SoundGroup::Documentary, "Film Projector Reel Spin", "documentary/film_projector_reel_spin", 2, 20.0F, true, 0, "Nostalgic rattle of a 16 mm projector", "Nostalgisches Rattern eines 16mm-Projektors"},
    {SoundGroup::Documentary, "Digital Data Counter Tick", "documentary/digital_data_counter_tick", 2, 3.0F, true, 0, "Fast count-up of numbers and statistics", "Schnelles Hochzählen von Zahlen/Statistiken"},
    {SoundGroup::Documentary, "Map Zoom Whoosh (Clean)", "documentary/map_zoom_whoosh", 2, 1.2F, false, 0, "Modern, elegant transition for 3D maps", "Moderner, eleganter Übergang für 3D-Karten"},
    {SoundGroup::Documentary, "Lower Third Pop & Slide", "documentary/lower_third_pop_slide", 2, 0.7F, false, 0, "Subtle, refined entrance of a lower third", "Subtiles, hochwertiges UI-Einblenden"},
    {SoundGroup::Documentary, "Sonar / Radar Ping", "documentary/sonar_radar_ping", 2, 3.5F, false, 0, "Precise locating tone with a long reverb tail", "Präziser Ortungston mit langem Hall-Auslauf"},
    {SoundGroup::Documentary, "Geiger Counter Clicks", "documentary/geiger_counter_clicks", 2, 12.0F, true, 0, "Irregular clicks for danger zones", "Unregelmäßiges Knacken für Gefahrenzonen"},
    {SoundGroup::Documentary, "Morse Code Transmission", "documentary/morse_code_transmission", 2, 10.0F, true, 0, "Historic radio signals", "Historische Funksignale"},
    {SoundGroup::Documentary, "Archival Tape Rewind", "documentary/archival_tape_rewind", 2, 2.2F, false, 0, "Fast rewind of a reel of tape", "Schnelles Zurückspulen einer Tonbandspule"},
    {SoundGroup::Documentary, "Pen Signature Scratch", "documentary/pen_signature_scratch", 2, 1.4F, false, 0, "Fountain pen on heavy paper", "Füllfederhalter auf schwerem Papier"},
    {SoundGroup::Documentary, "Subtle Editorial Bass Pulse", "documentary/subtle_editorial_bass_pulse", 2, 16.0F, true, 0, "Unobtrusive pulse for infographics", "Unaufdringlicher Taktgeber für Infografiken"},
    {SoundGroup::Documentary, "Globe / Satellite Whoosh", "documentary/globe_satellite_whoosh", 2, 1.8F, false, 0, "Soft rush of air for zooms on the Earth", "Weicher Luftzug bei Erd-Zooms"},
    {SoundGroup::Documentary, "Microfilm / Lens Focus Whir", "documentary/microfilm_lens_focus_whir", 2, 0.9F, false, 0, "Quiet whir of a camera lens", "Leises Surren eines Kameraobjektivs"},
    {SoundGroup::Documentary, "Gavel / Stamp Impact", "documentary/gavel_stamp_impact", 2, 1.1F, false, 0, "A stamp comes down on a document", "Stempel-Aufschlag auf ein Dokument"},
    {SoundGroup::Documentary, "Newsroom Ambience", "documentary/newsroom_ambience", 2, 45.0F, true, 0, "Quiet murmur of voices and ringing telephones", "Leises Stimmengewirr und Telefonklingeln"},
    {SoundGroup::Documentary, "Clean Glass Chime", "documentary/clean_glass_chime", 2, 2.4F, false, 0, "Refined bell accent for chapter headings", "Edler Glocken-Akzent für Kapitel-Überschriften"},
    {SoundGroup::Documentary, "Timeline Scrub Click", "documentary/timeline_scrub_click", 2, 0.15F, false, 0, "Fine snap on a timeline", "Feines Einrasten auf einer Zeitleiste"},
    {SoundGroup::Transition, "808 Sub-Bass Glide Boom", "transition/808_sub_bass_glide_boom", 2, 3.2F, false, 0, "Brutal 808 kick with a long pitch slide", "Brachialer 808-Kick mit langem Pitch-Slide"},
    {SoundGroup::Transition, "Whip-Pan Air Swish", "transition/whip_pan_air_swish", 2, 0.45F, false, 0, "Ultra-fast rush of air for a whip pan", "Ultraschneller Kameraschwenk-Luftzug"},
    {SoundGroup::Transition, "VHS / Tape Stop Slowdown", "transition/vhs_tape_stop_slowdown", 2, 1.5F, false, 0, "Turntable or tape effect that slows down", "Abbremsender Plattenspieler-/Tape-Effekt"},
    {SoundGroup::Transition, "RGB Glitch / Digital Tear", "transition/rgb_glitch_digital_tear", 2, 0.6F, false, 0, "Aggressive digital tear for cuts", "Aggressives digitales Zerreißen für Cuts"},
    {SoundGroup::Transition, "Cash Counter / Money Riffle", "transition/cash_counter_money_riffle", 2, 2.5F, false, 0, "Fast riffle through banknotes", "Schnelles Durchblättern von Geldscheinen"},
    {SoundGroup::Transition, "Jewelry / Chain Clink", "transition/jewelry_chain_clink", 2, 0.8F, false, 0, "Metallic clink for close-ups", "Metallisches Klirren für Nahaufnahmen"},
    {SoundGroup::Transition, "Sports Car Exhaust Rev & Pop", "transition/sports_car_exhaust_rev_pop", 2, 3.8F, false, 0, "Backfires and deep V8 roar", "Fehlzündungen und tiefes V8-Brüllen"},
    {SoundGroup::Transition, "Spray Paint Can Shake & Hiss", "transition/spray_paint_can_shake_hiss", 2, 2.4F, false, 0, "Rattle of the ball + spray", "Schütteln der Kugel + Sprühen"},
    {SoundGroup::Transition, "Vinyl Scratch & Backspin", "transition/vinyl_scratch_backspin", 2, 1.1F, false, 0, "Classic DJ rewind transition", "Klassischer DJ-Rewind-Übergang"},
    {SoundGroup::Transition, "Lighter Flick & Flame", "transition/lighter_flick_flame", 2, 1.3F, false, 0, "Lighter click + flame", "Zippo-Klicken + Flamme"},
    {SoundGroup::Transition, "Crowd Hype / Ad-Lib Echo", "transition/crowd_hype_ad_lib_echo", 2, 4.5F, false, 0, "Echoing shout in a large arena", "Hallender Ruf in einer großen Arena"},
    {SoundGroup::Transition, "Bass Drop Impact (Club)", "transition/bass_drop_impact", 2, 3.5F, false, 0, "Powerful sub hit after a beat break", "Druckvoller Sub-Schlag nach einem Beat-Break"},
    {SoundGroup::Transition, "Film Burn / Light Leak Sizzle", "transition/film_burn_light_leak_sizzle", 2, 1.4F, false, 0, "Warm analog crackle for light leaks", "Warmes analoges Knistern bei Lichteinfall"},
    {SoundGroup::Transition, "Speed-Ramp Riser", "transition/speed_ramp_riser", 2, 2.0F, false, 0, "Accelerating tone for time lapse", "Beschleunigender Ton beim Zeitraffer"},
    {SoundGroup::Transition, "Police Radio Squelch", "transition/police_radio_squelch", 2, 1.8F, false, 0, "Click of a radio message", "Funkspruch-Knacken"},
    {SoundGroup::Transition, "Helicopter Rotor Chop", "transition/helicopter_rotor_chop", 2, 20.0F, true, 0, "Low-flying helicopter over the set", "Tieffliegender Hubschrauber über dem Set"},
    {SoundGroup::Transition, "Heavy Bass Wobble Transition", "transition/heavy_bass_wobble_transition", 2, 1.6F, false, 0, "Modulated synthesizer transition", "Modulierter Synthesizer-Übergang"},
    {SoundGroup::Transition, "Camera Flash Bulb Pop", "transition/camera_flash_bulb_pop", 2, 0.9F, false, 0, "Discharge of a press photographer's flash", "Paparazzi-Blitzlicht-Entladung"},
    {SoundGroup::Transition, "Signature Studio End-Hit", "transition/signature_studio_end_hit", 2, 6.5F, false, 0, "The final, deep cinema hit on the logo", "Der finale, tiefe Kino-Schlag auf dem Logo"},
    {SoundGroup::Transition, "Anamorphic Lens Flare Shimmer", "transition/anamorphic_lens_flare_shimmer", 2, 3.0F, false, 0, "Crystalline shimmer of light for bright flares", "Kristallines Licht-Flimmern bei hellen Flares"},
    {SoundGroup::Nature, "Arctic Blizzard Gale Wind", "nature/arctic_blizzard_gale_wind", 2, 60.0F, true, 0, "Whipping snowstorm for surround channels", "Peitschender Schneesturm für Surround-Kanäle"},
    {SoundGroup::Nature, "Deep Pine Forest Twilight", "nature/deep_pine_forest_twilight", 2, 60.0F, true, 0, "Calm evening wind in tall conifers", "Ruhiger Abendwind in hohen Nadelbäumen"},
    {SoundGroup::Nature, "Open Ocean Storm Swell", "nature/open_ocean_storm_swell", 2, 60.0F, true, 0, "Rolling deep-sea waves in a 9.1 room", "Rollende Tiefsee-Wellen im 9.1-Raum"},
    {SoundGroup::Nature, "Abandoned Concrete Hall", "nature/abandoned_concrete_hall", 2, 45.0F, true, 0, "Cold room tone of a large hall", "Kalter Raumton (Room Tone) einer großen Halle"},
    {SoundGroup::Nature, "Heavy Rain on Metal Roof", "nature/heavy_rain_on_metal_roof", 2, 60.0F, true, 0, "Pelting rain for ceiling speakers", "Prasselnder Regen für Deckenlautsprecher"},
    {SoundGroup::Nature, "Night City Rain & Distant Traffic", "nature/night_city_rain_distant_traffic", 2, 60.0F, true, 0, "Neo-noir city at night", "Neo-Noir-Großstadt bei Nacht"},
    {SoundGroup::Nature, "Subway Tunnel Rumble", "nature/subway_tunnel_rumble", 2, 15.0F, false, 0, "Subway train passing below the street", "Vorbeifahrende U-Bahn unter der Straße"},
    {SoundGroup::Nature, "Desert Sandstorm Hiss", "nature/desert_sandstorm_hiss", 2, 45.0F, true, 0, "Fine sand whipping over dunes", "Feines Sand-Peitschen über Dünen"},
    {SoundGroup::Nature, "Server Room Cooling Fans", "nature/server_room_cooling_fans", 2, 45.0F, true, 0, "Even noise for tech and hacking scenes", "Gleichmäßiges Rauschen für Tech-/Hacking-Szenen"},
    {SoundGroup::Nature, "Campfire / Wreckage Crackle", "nature/campfire_wreckage_crackle", 2, 30.0F, true, 0, "Crackling fire after an explosion", "Knisterndes Feuer nach einer Explosion"},
    {SoundGroup::Nature, "Cave Water Drops Echo", "nature/cave_water_drops_echo", 2, 45.0F, true, 0, "Single drops of water with a large reverb", "Einzelne Wassertropfen mit großem Hall"},
    {SoundGroup::Nature, "Industrial Factory Machinery", "nature/industrial_factory_machinery", 2, 45.0F, true, 0, "Rhythmic pumps and hissing steam", "Rhythmische Pumpen und Dampf-Zischen"},
    {SoundGroup::Nature, "Helicopter Cockpit Interior", "nature/helicopter_cockpit_interior", 2, 30.0F, true, 0, "Muffled rotor drone from the inside", "Gedämpftes Rotor-Dröhnen von innen"},
    {SoundGroup::Nature, "Underwater Deep Abyss", "nature/underwater_deep_abyss", 2, 45.0F, true, 0, "Deep, powerful noise of the sea", "Tiefes, druckvolles Meeresrauschen"},
    {SoundGroup::Nature, "Crowd Murmur (Cinema/Arena)", "nature/crowd_murmur", 2, 45.0F, true, 0, "Tense murmur of voices before the start", "Gespanntes Stimmengewirr vor dem Start"},
    {SoundGroup::Nature, "Wind Chimes in Cold Breeze", "nature/wind_chimes_in_cold_breeze", 2, 30.0F, true, 0, "Metallic tinkling in lonely surroundings", "Metallisches Klimpern in einsamer Umgebung"},
    {SoundGroup::Nature, "Creaking Wooden Ship Hull", "nature/creaking_wooden_ship_hull", 2, 30.0F, true, 0, "Working wood in heavy seas", "Arbeitendes Holz bei starkem Seegang"},
    {SoundGroup::Nature, "Electrical Substation Hum", "nature/electrical_substation_hum", 2, 30.0F, true, 0, "50/100 Hz transformer hum", "50/100-Hz-Transformator-Brummen"},
    {SoundGroup::Nature, "Studio Silence Room Tone", "nature/studio_silence_room_tone", 2, 60.0F, true, 0, "Clean, neutral room bed under dialogue", "Sauberer, neutraler Raumteppich unter Dialogen"},
    {SoundGroup::Nature, "Cinematic Air Pressure Rise", "nature/cinematic_air_pressure_rise", 2, 4.0F, false, 0, "Swelling air pressure for scene changes", "Anschwellender Luftdruck für Szenenwechsel"},
#define FX_TRACK(title, stem, seconds, tempo, about, german)                                                                                        \
    {SoundGroup::Music, title, "music/" stem "/" stem "_mix", 2, seconds, true, tempo, about, german},                                              \
    {SoundGroup::Music, title " - Drums", "music/" stem "/" stem "_drums", 2, seconds, true, tempo, about, german, MusicPart::Drums},               \
    {SoundGroup::Music, title " - Bass", "music/" stem "/" stem "_bass", 2, seconds, true, tempo, about, german, MusicPart::Bass},                  \
    {SoundGroup::Music, title " - Synths", "music/" stem "/" stem "_synths", 2, seconds, true, tempo, about, german, MusicPart::Synths},            \
    {SoundGroup::Music, title " - Strings", "music/" stem "/" stem "_strings", 2, seconds, true, tempo, about, german, MusicPart::Strings}
    FX_TRACK("Orbital Dawn", "scifi", barsAt(100, 8), 100, "Science fiction: wide pads, arpeggio with echo, sub drone", "Science-Fiction: weite Pads, Arpeggio mit Echo, Sub-Dauerton"),
    FX_TRACK("Rise of the Titans", "trailer", barsAt(90, 8), 90, "Hero trailer: drums, hits and driving strings", "Hero-Trailer: Trommeln, Schläge und drängende Streicher"),
    FX_TRACK("Quiet Evidence", "documentary", barsAt(96, 8), 96, "Documentary: marimba and piano count along calmly", "Doku: Marimba und Klavier zählen ruhig mit"),
    FX_TRACK("Night Pursuit", "thriller", barsAt(120, 8), 120, "Thriller: restless bass, a chase in the dark, metal", "Thriller: rastloser Bass, Verfolgung im Dunkeln, Metall"),
    FX_TRACK("The Room Upstairs", "psycho", barsAt(75, 8), 75, "Psychological horror: detuned strings, heartbeat, music box", "Psycho-Horror: verstimmte Streicher, Herzschlag, Spieluhr"),
    FX_TRACK("Event Horizon", "event_horizon", 150.0F, 110, "Epic sci-fi trailer: pulse intro, rising strings, full-blast finale, hit and tail", "Epic Sci-Fi Trailer: Puls-Intro, Streicher-Steigerung, Full-Blast-Finale, Hit & Ausklang"),
    FX_TRACK("Cold Case Files", "cold_case_files", 180.0F, 92, "Investigative documentary: minimal piano, marimba and sub pulse, peak of tension, open ending", "Investigative Doku: Minimal-Klavier, Marimba & Sub-Puls, Spannungs-Peak, Offenes Ende"),
    FX_TRACK("Terra Nova", "terra_nova", 180.0F, 100, "Science and nature documentary: spherical pad, sublime strings and arpeggios, calm fade", "Wissenschafts- & Natur-Doku: Sphärisches Pad, Erhabene Streicher & Arpeggios, Ruhiges Ausgleiten"),
    FX_TRACK("Nightfall Protocol", "nightfall_protocol", 135.0F, 132, "Modern action thriller: cold synth bass, driving chase, escalation and hard cut", "Modern Action-Thriller: Kalter Synth-Bass, Treibende Verfolgungsjagd, Eskalation & Hard-Cut"),
    FX_TRACK("Inside the Mind", "inside_the_mind", 165.0F, 76, "Psychological thriller: atonal string clusters, heartbeat sub and dissonance, silence after the shock", "Psycho-Thriller: Atonale Streicher-Cluster, Herzschlag-Sub & Dissonanz, Schock-Stille"),
    FX_TRACK("808 Empire", "808_empire", 150.0F, 144, "Modern trap / rap video: dark bells, hard 808 drop, beat break, full hook and outro", "Modern Trap / Rap-Video: Düstere Glocken, Hard 808 Drop, Beat-Break, Full Hook & Outro"),
    FX_TRACK("Cyberpunk Rain", "cyberpunk_rain", 160.0F, 118, "Neon noir / synthwave: analog pads and rain, driving retro lead, fade-out", "Neon-Noir / Synthwave: Analog-Pads & Regen, Treibender Retro-Lead, Fade-Out"),
    FX_TRACK("Beyond the Horizon", "beyond_the_horizon", 120.0F, 84, "Emotional hero finale: solo cello and piano, large orchestra and choir, majestic final chord", "Emotional Hero Finale: Solo-Cello & Piano, Großes Orchester & Chor, Majestätischer Schlussakkord"),
    FX_TRACK("Chronos", "chronos", 90.0F, 124, "Tech showcase / UI and motion design: precise clicks, modern future garage beat, clean ending", "Tech-Showcase / UI & Motion Design: Präzise Klicks, Moderner Future-Garage-Beat, Sauberer Abschluss"),
    FX_TRACK("Abyssal Trench", "abyssal_trench", 210.0F, 70, "Deep sea / space documentary: continuous, hypnotic ambient bed for long passages of narration", "Tiefsee / Weltraum-Doku: Kontinuierliches, hypnoseartiges Ambient-Bett für lange Erklärpassagen")
#undef FX_TRACK
}};

const char* groupLabel(SoundGroup group) noexcept {
    switch (group) {
    case SoundGroup::SciFi: return "Sci-Fi & Energy";
    case SoundGroup::Destruction: return "Destruction & Physics";
    case SoundGroup::Thriller: return "Thriller & Horror";
    case SoundGroup::Documentary: return "Documentary";
    case SoundGroup::Transition: return "Rap & Cinema Transitions";
    case SoundGroup::Nature: return "Nature & Room Tones";
    case SoundGroup::Music: break;
    }
    return "Music & Scoring";
}

int soundIndex(const char* file) noexcept {
    for (std::size_t index = 0; index < SoundCatalog.size(); ++index) {
        if (std::strcmp(SoundCatalog[index].file, file) == 0) {
            return static_cast<int>(index);
        }
    }
    return -1;
}

QString soundPath(const CatalogSound& sound) {
    return ProgramFiles::resource(QStringLiteral("audio/library/") + QLatin1String(sound.file) + QStringLiteral(".flac"));
}

bool soundLibraryInstalled() {
    return std::any_of(SoundCatalog.begin(), SoundCatalog.end(), [](const CatalogSound& sound) { return QFileInfo::exists(soundPath(sound)); });
}

QString installedSound(const QString& path) {
    constexpr QLatin1String Folder("/resources/audio/");
    const qsizetype at = path.lastIndexOf(Folder);
    const qsizetype dot = path.lastIndexOf(QLatin1Char('.'));
    if (at < 0 || dot < at) {
        return {};
    }
    QString file = path.mid(at + Folder.size(), dot - at - Folder.size());
    file.remove(0, file.indexOf(QLatin1Char('/')) + 1); // the folder of the library
    for (const CatalogSound& sound : SoundCatalog) {
        // Before 1.1 the group was a part of the name: action_808_sub_punch.
        const QString now = QLatin1String(sound.file);
        const QString folder = now.section(QLatin1Char('/'), 0, 0);
        const QString before = (folder == QLatin1String("impact") ? QStringLiteral("action") : folder) + QLatin1Char('_') + now.section(QLatin1Char('/'), 1);
        if (file == now || file == before) {
            return soundPath(sound);
        }
    }
    return {};
}
