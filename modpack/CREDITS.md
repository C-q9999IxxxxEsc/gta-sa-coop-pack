# Credits and provenance

This is a distribution/integration of multiple projects, not a claim of authorship
over third-party mods. Each component retains its own terms.

| Component | Author / source | Selected version |
|---|---|---|
| SA:COOP | [Karimov-Akbar and contributors](https://github.com/Karimov-Akbar/sa-coop) | Upstream 0.3.5, base commit `da08189`, plus local fixes |
| SilentPatch | [Silent](https://github.com/CookiePLMonster/SilentPatch) | Audited installed binary, SHA-256 pinned |
| Widescreen Fix | [ThirteenAG and contributors](https://github.com/ThirteenAG/WidescreenFixesPack/releases/tag/gtasa-wshps) | Archived `gtasa-wshps` |
| Mod Loader | [LINK/2012 and contributors](https://github.com/thelink2012/modloader) | 0.3.10 |
| Framerate Vigilante | Junior_Djjr / MixMods | 01/10/26 (MM/DD/YY), GTA SA build |
| Fair Police | Junior_Djjr / MixMods (original gameplay design) | v1.2 reference; native co-op implementation maintained here |
| Gasoline Mod | ArtemQa146 (original CLEO gameplay design & station layout) | Reference CLEO scripts; native co-op implementation maintained here |
| Authentic Clothing Pack | Supplied V2 readme and its contributor credits | V2 |
| ShoppingDatLimitAdjuster | ArtemMaps/wuzimu7171 | Clothing Pack V2 supplied binary |

SA:COOP source, ENet, MinHook and FontAwesome notices are copied into
`coop/licenses`. Mod Loader's license and library notices remain in
`modloader/.data`. SilentPatch's and the clothing pack's supplied readmes remain
in `ReadMe`. Additional notices accompany this document.

Framerate Vigilante contributions: ThirteenAG, HzanRsxa2959, martonp96, 0x416c69,
void. Keep the game's frame limiter enabled.

Clothing pack contributors listed in the supplied readme: endochronic,
lowpolyped, Duckie B, Lividkilla/CJ, ArtemMaps/wuzimu7171, UnitedMel, B-Dup's and
associates, ebrahem1, crow-crow, subhuman67859, Kalikokyle, Talha Hyder,
Slurpaza and Tony Iron. The readme links to
https://gtaforums.com/topic/985222-endochronics-thrift-store/.

The custom mouse/car-entry changes, `PedRobbery.asi`, `DirectoryLimits.asi`, and
the shopping compatibility loader are maintained in this repository. The shopping
vendor DLL is unmodified, only renamed from `.asi` to `.dll` for controlled
initialization.

Co-op animation, skin and voice content is inherited from upstream's `package/coop`.
See the [upstream SA:COOP repository](https://github.com/Karimov-Akbar/sa-coop) for upstream asset credits.
