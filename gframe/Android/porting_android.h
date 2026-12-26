#ifndef PORTING_ANDROID_H
#define PORTING_ANDROID_H

#include <cstdint>
#include <vector>
#include <functional>
#include <string>
#include "../text_types.h"
#include "../address.h"

namespace irr {
class IrrlichtDevice;
struct SEvent;
}

namespace ygo {
class ClientCard;
}

struct android_app;

namespace porting {
/** java app **/
extern android_app* app_global;

extern std::string internal_storage;

bool transformEvent(const irr::SEvent& event, bool& stopPropagation);

void showComboBox(const std::vector<std::string>& parameters, int selected);

std::vector<epro::Address> getLocalIP();

void launchWindbot(epro::path_stringview args);

void addWindbotDatabase(epro::path_stringview args);

void installUpdate(epro::path_stringview args);

void openUrl(epro::path_stringview url);

void openFile(epro::path_stringview file);

void shareFile(epro::path_stringview file);

void setTextToClipboard(epro::wstringview text);

const wchar_t* getTextFromClipboard();

void dispatchQueuedMessages();

void showErrorDialog(epro::stringview context, epro::stringview message);

bool createFolderUri(epro::path_stringview fileUri);

bool deleteFileUri(epro::path_stringview fileUri);

int openFdFromUri(epro::path_stringview fileUri, epro::path_stringview mode);

std::vector<epro::path_string> listFilesInFolder(epro::path_stringview folderUri);

/** Dual screen companion (secondary display, e.g. Retroid Pocket Duo / AYN Thor).
 *  All of these are cheap no-ops on the Java side when no secondary display is present. **/
void dualScreenShowCard(uint32_t code, epro::wstringview name, epro::wstringview info,
						epro::wstringview data, epro::wstringview setname,
						epro::wstringview passcode, epro::wstringview text);

void dualScreenClearCard();

void dualScreenAddLog(epro::wstringview line);

void dualScreenClearLog();

void dualScreenAddChat(epro::wstringview line);

void dualScreenClearChat();

/** Called once per frame from the main loop: gamepad cursor, controls mirroring. **/
void dualScreenFrame(uint32_t delta_ms);

/** Draws the gamepad cursor on top of everything else. **/
void dualScreenDrawOverlay();

void dualScreenSetActive(bool active);
void dualScreenQueue(std::function<void()> fn);
void dualScreenClickIndex(int index);
void dualScreenOpenSearch();
void dualScreenSelectCombo(int which, int index);
void dualScreenSetting(int index, int value);
void dualScreenPickZone(int bit);
void dualScreenSetAccent(uint32_t argb);
void dualScreenSetBindings(const std::vector<int>& codes);
void dualScreenCaptureButton(bool on);
void dualScreenSetPadOptions(int speed_pct, int snap, int hide_ms, int deadzone_pct, bool invert_scroll);
void dualScreenDrawStarfield(uint32_t delta_ms);
void dualScreenDrawGalaxy(uint32_t delta_ms);
void dualScreenDeckCard(int op, int code);
void dualScreenEditDeckName();
void dualScreenPile(int which);
void dualScreenPickCard(int index, bool info_only);
void dualScreenOpenPile(int location);
void dualScreenRequestImage(int code);
/** Replaces the game screen backgrounds with the companion theme (empty: restore the skin's). **/
void dualScreenSetBackground(std::vector<uint32_t> pixels, int width, int height, bool menu);
void dualScreenChat();
void dualScreenSetKeyboard(bool open);
void dualScreenSetScrolling(bool scrolling);
void dualScreenSetNintendoLayout(bool nintendo);
void dualScreenTogglePanel();
/** True while the side panel is hidden and the field should fill the game screen. **/
bool dualScreenWideField();
/** True while the controller's selection frame marks the card or zone on the field. **/
bool dualScreenFieldCursor();
/** Size of a card when drawn: a little bigger for the hand card under the selection frame. **/
float dualScreenCardScale(const ygo::ClientCard* card);
void dualScreenCardOp(int index, int op);
void dualScreenCloseList();

static inline bool pathIsUri(epro::path_stringview path) {
	return starts_with(path, EPRO_TEXT("content://"));
}
}

#endif //PORTING_ANDROID_H
