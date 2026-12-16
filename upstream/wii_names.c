/* Host-side names for decomp functions and data, so the published host code
 * does not name them. Built with the game flags (decomp headers). */
extern int bondinvAddInvItem(int);
extern float *bondviewGetCurrentPlayersPosition(void);
extern unsigned int ptr_logo_and_walletbond_DL;

int wii_give_item(int item) { return bondinvAddInvItem(item); }
float *wii_player_position(void) { return bondviewGetCurrentPlayersPosition(); }
unsigned int wii_logo_dl(void) { return ptr_logo_and_walletbond_DL; }
