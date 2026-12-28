# CR Combat Training: walk-in carrier and dropship ride

- **Result:** Pass. The dropship flies pad, carrier bay, pad with the player aboard, on foot and in the Scout. Save and load on the way up, on the carrier and on the way down, a fall from the carrier, and the pad landing all work. Flames, dust and the swinging engine pods look right from outside. The scripted test player won the full training.
- **Setup:** GOG test copy, `openshim.dll` `e02e9757253e`, `exu.dll` `f96a6a06ef89`; one passing run each. The Scout ride, the outside view and the full training used the final build; the other runs came before the engine effects.
- **Not covered:** DX9, the campaign's own dropship scenes with the shared flame fix, and a player's own hands on the controls. After a load in mid-cruise the engine pods swing aft once more.
- **PR, test mission:** GrizzlyOne95/Battlezone98Redux_CampaignReimagined#952, `crtrn01`
