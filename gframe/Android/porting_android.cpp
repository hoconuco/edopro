#ifndef __ANDROID__
#error This file may only be compiled for android!
#endif

#include <IGUICheckBox.h>
#include <IGUIScrollBar.h>
#include <IGUIComboBox.h>
#include <IGUIStaticText.h>
#include "porting_android.h"

#include <android_native_app_glue.h>
#include <jni.h>
#include <irrlicht.h>
#include <array>
#include <vector>
#include <atomic>
#include <algorithm>
#include <cmath>
#include <functional>
#include <utility>
#include <unistd.h>
#include <netinet/in.h>
#include "../log.h"
#include "../bufferio.h"
#include "../sound_manager.h"
#include "../game_config.h"
#include "../game.h"
#include "../epro_mutex.h"
#include "../epro_thread.h"
#include "../utils.h"
#include "../image_downloader.h"
#include "../fmt.h"
#include "../CGUIImageButton/CGUIImageButton.h"
#include "../client_card.h"
#include "../client_field.h"
#include "../materials.h"
#include "../ocgapi_constants.h"
#include "../data_manager.h"

#define JPARAMS(...)  "(" __VA_ARGS__ ")"
#define JARRAY(...) "[" __VA_ARGS__
#define JSTRING "Ljava/lang/String;"
#define JINT "I"
#define JVOID "V"
#define JBYTE "B"
#define JBOOL "Z"

namespace {

std::string JstringtoCA(JNIEnv* env, const jstring& jnistring) {
	if(!jnistring)
		return "";

	const auto stringClass = env->GetObjectClass(jnistring);
	const auto getBytes = env->GetMethodID(stringClass, "getBytes", JPARAMS(JSTRING)JARRAY(JBYTE));
	jstring UTF8_STRING = env->NewStringUTF("UTF-8");
	// calls: byte[] stringJbytes = jnistring.getBytes("UTF-8")
	const auto stringJbytes = static_cast<jbyteArray>(env->CallObjectMethod(jnistring, getBytes, UTF8_STRING));

	size_t length = (size_t)env->GetArrayLength(stringJbytes);
	jbyte* pBytes = env->GetByteArrayElements(stringJbytes, nullptr);

	std::string ret{ (char*)pBytes, length };
	env->ReleaseByteArrayElements(stringJbytes, pBytes, JNI_ABORT);

	env->DeleteLocalRef(stringJbytes);
	env->DeleteLocalRef(stringClass);
	env->DeleteLocalRef(UTF8_STRING);
	return ret;
}

// A Java exception left pending on the game thread (which never returns to Java) makes every
// later call into Java silently do nothing, so the bottom screen would freeze on whatever it
// showed last. Clear it right away and keep its text so the screen can show what went wrong.
std::string dual_java_error;
uint32_t dual_java_error_age = 0, dual_sent_ago = 0;
bool dualCheckJava(JNIEnv* env) {
	if(!env->ExceptionCheck())
		return true;
	jthrowable ex = env->ExceptionOccurred();
	env->ExceptionClear();
	dual_java_error = "Java error";
	if(ex) {
		jclass cls = env->GetObjectClass(ex);
		jmethodID toString = env->GetMethodID(cls, "toString", "()Ljava/lang/String;");
		if(toString) {
			auto js = static_cast<jstring>(env->CallObjectMethod(ex, toString));
			if(!env->ExceptionCheck() && js) {
				const char* chars = env->GetStringUTFChars(js, nullptr);
				dual_java_error = chars ? chars : "Java error";
				env->ReleaseStringUTFChars(js, chars);
				env->DeleteLocalRef(js);
			}
		}
		env->ExceptionClear();
		env->DeleteLocalRef(cls);
		env->DeleteLocalRef(ex);
	}
	return false;
}

inline std::wstring JstringtoCW(JNIEnv* env, const jstring& jnistring) {
	return BufferIO::DecodeUTF8(JstringtoCA(env, jnistring));
}

jstring NewJavaString(JNIEnv* env, epro::stringview string) {
	jbyteArray jBuff = env->NewByteArray(string.size());
	env->SetByteArrayRegion(jBuff, 0, string.size(), (jbyte*)string.data());
	jclass cls_String = env->FindClass("java/lang/String");
	jmethodID String_new = env->GetMethodID(cls_String, "<init>", JPARAMS(JARRAY(JBYTE)JSTRING)JVOID);
	jstring UTF8_STRING = env->NewStringUTF("UTF-8");
	// calls: String ret = new String(jBuff, "UTF-8")
	jstring ret = static_cast<jstring>(env->NewObject(cls_String, String_new, jBuff, UTF8_STRING));

	env->DeleteLocalRef(jBuff);
	env->DeleteLocalRef(UTF8_STRING);
	env->DeleteLocalRef(cls_String);
	return ret;
}

epro::mutex* queued_messages_mutex = nullptr;
std::atomic_bool error_dialog_returned{ true };
std::deque<std::function<void()>>* events = nullptr;
std::unique_ptr<std::unique_lock<epro::mutex>> mainGameMutex = nullptr;
}

extern "C" {
	JNIEXPORT void JNICALL Java_io_github_edo9300_edopro_EpNativeActivity_putMessageBoxResult(
		JNIEnv* env, jclass thiz, jstring textString, jboolean send_enter) {
		if(porting::app_global->userData) {
			queued_messages_mutex->lock();
			events->emplace_back([send_enter, text = JstringtoCW(env, textString)](){
				auto device = static_cast<irr::IrrlichtDevice*>(porting::app_global->userData);
				auto irrenv = device->getGUIEnvironment();
				auto element = irrenv->getFocus();
				if(element && element->getType() == irr::gui::EGUIET_EDIT_BOX) {
					auto editbox = static_cast<irr::gui::IGUIEditBox*>(element);
					editbox->setText(text.data());
					irrenv->removeFocus(editbox);
					irrenv->setFocus(editbox->getParent());
					irr::SEvent changeEvent;
					changeEvent.EventType = irr::EET_GUI_EVENT;
					changeEvent.GUIEvent.Caller = editbox;
					changeEvent.GUIEvent.Element = 0;
					changeEvent.GUIEvent.EventType = irr::gui::EGET_EDITBOX_CHANGED;
					editbox->getParent()->OnEvent(changeEvent);
					if(send_enter) {
						irr::SEvent enterEvent;
						enterEvent.EventType = irr::EET_GUI_EVENT;
						enterEvent.GUIEvent.Caller = editbox;
						enterEvent.GUIEvent.Element = 0;
						enterEvent.GUIEvent.EventType = irr::gui::EGET_EDITBOX_ENTER;
						editbox->getParent()->OnEvent(enterEvent);
					}
				}
			});
			queued_messages_mutex->unlock();
		}
	}

	JNIEXPORT void JNICALL Java_io_github_edo9300_edopro_EpNativeActivity_putComboBoxResult(
		JNIEnv* env, jclass thiz, jint index) {
		if(porting::app_global->userData) {
			queued_messages_mutex->lock();
			events->emplace_back([index]() {
				auto device = static_cast<irr::IrrlichtDevice*>(porting::app_global->userData);
				auto irrenv = device->getGUIEnvironment();
				auto element = irrenv->getFocus();
				if(element && element->getType() == irr::gui::EGUIET_COMBO_BOX) {
					auto combobox = static_cast<irr::gui::IGUIComboBox*>(element);
					combobox->setSelected(index);
					irr::SEvent changeEvent;
					changeEvent.EventType = irr::EET_GUI_EVENT;
					changeEvent.GUIEvent.Caller = combobox;
					changeEvent.GUIEvent.Element = 0;
					changeEvent.GUIEvent.EventType = irr::gui::EGET_COMBO_BOX_CHANGED;
					combobox->getParent()->OnEvent(changeEvent);
				}
			});
			queued_messages_mutex->unlock();
		}
	}

	JNIEXPORT void JNICALL Java_io_github_edo9300_edopro_EpNativeActivity_errorDialogReturn(
		JNIEnv* env, jclass thiz) {
		error_dialog_returned = true;
	}
}

namespace porting {

std::string internal_storage = "";
std::string working_directory = "";

android_app* app_global = nullptr;
JNIEnv* jnienv = nullptr;
jclass       nativeActivity;

struct JniAttacher {
	static constexpr auto default_attach_args = [] {
		JavaVMAttachArgs attachArgs{};
		attachArgs.version = JNI_VERSION_1_6;
		attachArgs.name = 0;
		attachArgs.group = nullptr;
		return attachArgs;
	}();

	JNIEnv* env;
	JniAttacher() {
		if(ygo::Utils::IsMainThread()) {
			env = jnienv;
			return;
		}
		auto attach_args = default_attach_args;
		if(app_global->activity->vm->AttachCurrentThread(&env, &attach_args) == JNI_ERR) {
			LOGE("Couldn't attach current thread");
			exit(-1);
		}
	}
	~JniAttacher() {
		if(ygo::Utils::IsMainThread()) {
			return;
		}
		app_global->activity->vm->DetachCurrentThread();
	}
};

std::vector<std::string> GetExtraParameters() {
	std::vector<std::string> ret;
	ret.push_back("");//dummy arg 0

	jobject me = app_global->activity->clazz;

	jclass acl = jnienv->GetObjectClass(me); //class pointer of NativeActivity
	jmethodID giid = jnienv->GetMethodID(acl, "getIntent", JPARAMS()"Landroid/content/Intent;");
	jobject intent = jnienv->CallObjectMethod(me, giid); //Got our intent

	jnienv->DeleteLocalRef(acl);

	jclass icl = jnienv->GetObjectClass(intent); //class pointer of Intent
	jmethodID gseid = jnienv->GetMethodID(icl, "getStringArrayExtra", JPARAMS(JSTRING)JARRAY(JSTRING));
	jnienv->DeleteLocalRef(icl);

	auto argstring = jnienv->NewStringUTF("ARGUMENTS");

	jobjectArray stringArrays = (jobjectArray)jnienv->CallObjectMethod(intent, gseid, argstring);

	jnienv->DeleteLocalRef(argstring);
	jnienv->DeleteLocalRef(intent);

	int size = jnienv->GetArrayLength(stringArrays);

	for(int i = 0; i < size; ++i) {
		jstring string = (jstring)jnienv->GetObjectArrayElement(stringArrays, i);
		ret.push_back(JstringtoCA(jnienv, string));
		jnienv->DeleteLocalRef(string);
	}
	jnienv->DeleteLocalRef(stringArrays);
	return ret;
}

jclass findClass(std::string classname, JNIEnv* env = nullptr) {
	env = env ? env : jnienv;
	if(env == nullptr)
		return 0;

	jclass nativeactivity = env->FindClass("android/app/NativeActivity");
	jmethodID getClassLoader = env->GetMethodID(nativeactivity, "getClassLoader", JPARAMS()"Ljava/lang/ClassLoader;");
	jobject cls = env->CallObjectMethod(app_global->activity->clazz, getClassLoader);
	jclass classLoader = env->FindClass("java/lang/ClassLoader");
	jmethodID findClass = env->GetMethodID(classLoader, "loadClass", JPARAMS(JSTRING)"Ljava/lang/Class;");
	jstring strClassName = env->NewStringUTF(classname.c_str());
	auto ret = static_cast<jclass>(env->CallObjectMethod(cls, findClass, strClassName));

	jnienv->DeleteLocalRef(nativeactivity);
	jnienv->DeleteLocalRef(cls);
	jnienv->DeleteLocalRef(classLoader);
	jnienv->DeleteLocalRef(strClassName);

	return ret;
}

void initAndroid() {
	jnienv = nullptr;
	JavaVM* jvm = app_global->activity->vm;
	JavaVMAttachArgs lJavaVMAttachArgs;
	lJavaVMAttachArgs.version = JNI_VERSION_1_6;
	lJavaVMAttachArgs.name = "Edopro NativeThread";
	lJavaVMAttachArgs.group = nullptr;
	if(jvm->AttachCurrentThread(&jnienv, &lJavaVMAttachArgs) == JNI_ERR) {
		LOGE("Couldn't attach current thread");
		exit(-1);
	}
	auto localNativeActivity = findClass("io/github/edo9300/edopro/EpNativeActivity");
	if(!localNativeActivity) {
		LOGE("Couldn't retrieve nativeActivity");
		exit(-1);
	}
	nativeActivity = static_cast<jclass>(jnienv->NewGlobalRef(localNativeActivity));
	jnienv->DeleteLocalRef(localNativeActivity);
}

void cleanupAndroid() {
	JavaVM* jvm = app_global->activity->vm;
	jnienv->DeleteGlobalRef(nativeActivity);
	jvm->DetachCurrentThread();
}

void displayKeyboard(bool pShow) {
	// Retrieves NativeActivity.
	jobject lNativeActivity = app_global->activity->clazz;
	jclass ClassNativeActivity = jnienv->GetObjectClass(lNativeActivity);

	// Retrieves Context.INPUT_METHOD_SERVICE.
	jclass ClassContext = jnienv->FindClass("android/content/Context");
	jfieldID FieldINPUT_METHOD_SERVICE =
		jnienv->GetStaticFieldID(ClassContext,
								 "INPUT_METHOD_SERVICE", "Ljava/lang/String;");
	jobject INPUT_METHOD_SERVICE =
		jnienv->GetStaticObjectField(ClassContext,
									 FieldINPUT_METHOD_SERVICE);

	jnienv->DeleteLocalRef(ClassContext);

	// Runs getSystemService(Context.INPUT_METHOD_SERVICE).
	jclass ClassInputMethodManager = jnienv->FindClass(
		"android/view/inputmethod/InputMethodManager");
	jmethodID MethodGetSystemService = jnienv->GetMethodID(
		ClassNativeActivity, "getSystemService", JPARAMS(JSTRING)"Ljava/lang/Object;");
	jobject lInputMethodManager = jnienv->CallObjectMethod(
		lNativeActivity, MethodGetSystemService,
		INPUT_METHOD_SERVICE);

	jnienv->DeleteLocalRef(INPUT_METHOD_SERVICE);

	// Runs getWindow().getDecorView().
	jmethodID MethodGetWindow = jnienv->GetMethodID(
		ClassNativeActivity, "getWindow", JPARAMS()"Landroid/view/Window;");
	jobject lWindow = jnienv->CallObjectMethod(lNativeActivity,
											   MethodGetWindow);
	jclass ClassWindow = jnienv->FindClass(
		"android/view/Window");
	jmethodID MethodGetDecorView = jnienv->GetMethodID(
		ClassWindow, "getDecorView", JPARAMS()"Landroid/view/View;");
	jobject lDecorView = jnienv->CallObjectMethod(lWindow,
												  MethodGetDecorView);

	jnienv->DeleteLocalRef(lWindow);
	jnienv->DeleteLocalRef(ClassWindow);

	jint lFlags = 0;
	if(pShow) {
		// Runs lInputMethodManager.showSoftInput(...).
		jmethodID MethodShowSoftInput = jnienv->GetMethodID(
			ClassInputMethodManager, "showSoftInput", JPARAMS("Landroid/view/View;" JINT)JBOOL);
		(void)jnienv->CallBooleanMethod(
			lInputMethodManager, MethodShowSoftInput,
			lDecorView, lFlags);
	} else {
		// Runs lWindow.getViewToken()
		jclass ClassView = jnienv->FindClass(
			"android/view/View");
		jmethodID MethodGetWindowToken = jnienv->GetMethodID(
			ClassView, "getWindowToken", JPARAMS()"Landroid/os/IBinder;");

		jnienv->DeleteLocalRef(ClassView);

		jobject lBinder = jnienv->CallObjectMethod(lDecorView,
												   MethodGetWindowToken);

		// lInputMethodManager.hideSoftInput(...).
		jmethodID MethodHideSoftInput = jnienv->GetMethodID(
			ClassInputMethodManager, "hideSoftInputFromWindow",
			JPARAMS("Landroid/os/IBinder;" JINT)JBOOL);
		(void)jnienv->CallBooleanMethod(
			lInputMethodManager, MethodHideSoftInput,
			lBinder, lFlags);

		jnienv->DeleteLocalRef(lBinder);
	}

	jnienv->DeleteLocalRef(ClassNativeActivity);
	jnienv->DeleteLocalRef(lInputMethodManager);
	jnienv->DeleteLocalRef(ClassInputMethodManager);
	jnienv->DeleteLocalRef(lDecorView);
}

void showInputDialog(epro::path_stringview current) {
	// Tell the companion keyboard what kind of box this is: 1 = password, 2 = numbers only
	if(auto* focus = ygo::mainGame ? ygo::mainGame->env->getFocus() : nullptr) {
		if(focus->getType() == irr::gui::EGUIET_EDIT_BOX) {
			int flags = 0;
			if(static_cast<irr::gui::IGUIEditBox*>(focus)->isPasswordBox())
				flags |= 1;
			const auto id = focus->getID();
			if(id == ygo::EDITBOX_NUMERIC || id == ygo::EDITBOX_PORT_BOX)
				flags |= 2;
			jmethodID hint = jnienv->GetMethodID(nativeActivity, "dualScreenKeyboardHint", JPARAMS(JINT)JVOID);
			if(hint) {
				jnienv->CallVoidMethod(app_global->activity->clazz, hint, static_cast<jint>(flags));
				dualCheckJava(jnienv);
			} else
				jnienv->ExceptionClear();
		}
	}
	jmethodID showdialog = jnienv->GetMethodID(nativeActivity, "showDialog", JPARAMS(JSTRING)JVOID);

	if(showdialog == 0) {
		assert("porting::showInputDialog unable to find java show dialog method" == 0);
	}

	jstring jcurrent = NewJavaString(jnienv, current);

	jnienv->CallVoidMethod(app_global->activity->clazz, showdialog, jcurrent);

	jnienv->DeleteLocalRef(jcurrent);
}

void showComboBox(const std::vector<std::string>& parameters, int selected) {
	(void)selected;
	jmethodID showbox = jnienv->GetMethodID(nativeActivity, "showComboBox", JPARAMS(JARRAY(JSTRING))JVOID);

	jsize len = parameters.size();
	jobjectArray jlist = jnienv->NewObjectArray(len, jnienv->FindClass("java/lang/String"), 0);

	for(size_t i = 0; i < parameters.size(); i++) {
		auto jstring = NewJavaString(jnienv, parameters[i]);
		jnienv->SetObjectArrayElement(jlist, i, jstring);
		jnienv->DeleteLocalRef(jstring);
	}

	jnienv->CallVoidMethod(app_global->activity->clazz, showbox, jlist);

	jnienv->DeleteLocalRef(jlist);
}

bool transformEvent(const irr::SEvent& event, bool& stopPropagation) {
	switch(event.EventType) {
		case irr::EET_MOUSE_INPUT_EVENT: {
			if(event.MouseInput.Event == irr::EMIE_LMOUSE_PRESSED_DOWN) {
				auto hovered = ygo::mainGame->env->getRootGUIElement()->getElementFromPoint({ event.MouseInput.X, event.MouseInput.Y });
				if(hovered && hovered->isEnabled()) {
					if(hovered->getType() == irr::gui::EGUIET_EDIT_BOX) {
						bool retval = hovered->OnEvent(event);
						if(retval)
							ygo::mainGame->env->setFocus(hovered);
						if(ygo::gGameConfig->native_keyboard) {
							porting::displayKeyboard(true);
						} else {
							porting::showInputDialog(BufferIO::EncodeUTF8(((irr::gui::IGUIEditBox*)hovered)->getText()));
						}
						stopPropagation = retval;
						return retval;
					}
				}
			}
			break;
		}
		case irr::EET_KEY_INPUT_EVENT: {
			if(ygo::gGameConfig->native_keyboard && event.KeyInput.Key == irr::KEY_RETURN) {
				porting::displayKeyboard(false);
			}
			break;
		}
		case irr::EET_SYSTEM_EVENT: {
			stopPropagation = false;
			switch(event.SystemEvent.AndroidCmd.Cmd) {
				case APP_CMD_PAUSE: {
					ygo::mainGame->SaveConfig();
					ygo::gSoundManager->PauseMusic(true);
					if(mainGameMutex == nullptr)
						mainGameMutex = std::unique_ptr<std::unique_lock<epro::mutex>>(new std::unique_lock<epro::mutex>(ygo::mainGame->gMutex));
					break;
				}
				case APP_CMD_STOP: {
					mainGameMutex = nullptr;
					break;
				}
				case APP_CMD_GAINED_FOCUS:
				case APP_CMD_LOST_FOCUS: {
					stopPropagation = true;
					break;
				}
				case APP_CMD_RESUME: {
					ygo::gSoundManager->PauseMusic(false);
					mainGameMutex = nullptr;
					break;
				}
				default: break;
			}
			return true;
		}
		default: break;
	}
	return false;
}

std::vector<epro::Address> getLocalIP() {
	std::vector<epro::Address> addresses;
	jmethodID getIP = jnienv->GetMethodID(nativeActivity, "getLocalIpAddresses", JPARAMS()JARRAY(JARRAY(JBYTE)));
	if(getIP == 0) {
		assert("porting::getLocalIP unable to find java getLocalIpAddresses method" == 0);
	}
	jobjectArray ipArray = (jobjectArray)jnienv->CallObjectMethod(app_global->activity->clazz, getIP);
	int size = jnienv->GetArrayLength(ipArray);

	for(int i = 0; i < size; ++i) {
		jbyteArray ipBuffer = static_cast<jbyteArray>(jnienv->GetObjectArrayElement(ipArray, i));
		int ipBufferSize = jnienv->GetArrayLength(ipBuffer);
		(void)ipBufferSize;
		jbyte* ipJava = jnienv->GetByteArrayElements(ipBuffer, nullptr);
		if(ipBufferSize == 4) {
			addresses.emplace_back(ipJava, epro::Address::INET);
		} else {
			addresses.emplace_back(ipJava, epro::Address::INET6);
		}
		jnienv->ReleaseByteArrayElements(ipBuffer, ipJava, JNI_ABORT);
		jnienv->DeleteLocalRef(ipBuffer);
	}

	jnienv->DeleteLocalRef(ipArray);
	return addresses;
}

bool createFolderUri(epro::path_stringview folderUri) {
	JniAttacher jni;
	jmethodID contentUriCreateDirectory = jni.env->GetMethodID(nativeActivity, "contentUriCreateDirectory", JPARAMS(JSTRING)JBOOL);
	jstring jfolderUri = NewJavaString(jni.env, folderUri);
	jboolean removed = jni.env->CallBooleanMethod(app_global->activity->clazz, contentUriCreateDirectory, jfolderUri);
	jni.env->DeleteLocalRef(jfolderUri);
	return removed;
}

bool deleteFileUri(epro::path_stringview fileUri) {
	JniAttacher jni;
	jmethodID contentUriRemoveFile = jni.env->GetMethodID(nativeActivity, "contentUriRemoveFile", JPARAMS(JSTRING)JBOOL);
	jstring jfileUri = NewJavaString(jni.env, fileUri);
	jboolean removed = jni.env->CallBooleanMethod(app_global->activity->clazz, contentUriRemoveFile, jfileUri);
	jni.env->DeleteLocalRef(jfileUri);
	return removed;
}

int openFdFromUri(epro::path_stringview fileUri, epro::path_stringview mode) {
	JniAttacher jni;
	jmethodID openContentUri = jni.env->GetMethodID(nativeActivity, "openContentUri", JPARAMS(JSTRING JSTRING)JINT);
	jstring jfileUri = NewJavaString(jni.env, fileUri);
	jstring jfileMode = NewJavaString(jni.env, mode);
	jint fd = jni.env->CallIntMethod(app_global->activity->clazz, openContentUri, jfileUri, jfileMode);
	jni.env->DeleteLocalRef(jfileMode);
	jni.env->DeleteLocalRef(jfileUri);
	return fd;
}

std::vector<epro::path_string> listFilesInFolder(epro::path_stringview folderUri) {
	JniAttacher jni;
	std::vector<epro::path_string> ret;
	jmethodID listFolderUri = jni.env->GetMethodID(nativeActivity, "listFolderUri", JPARAMS(JSTRING)JARRAY(JSTRING));
	jstring jfolderUri = NewJavaString(jni.env, folderUri);
	jobjectArray jFilesArray = (jobjectArray)jni.env->CallObjectMethod(app_global->activity->clazz, listFolderUri, jfolderUri);
	jni.env->DeleteLocalRef(jfolderUri);

	int size = jni.env->GetArrayLength(jFilesArray);

	for(int i = 0; i < size; ++i) {
		jstring filename = static_cast<jstring>(jni.env->GetObjectArrayElement(jFilesArray, i));
		ret.push_back(JstringtoCA(jni.env, filename));
		jni.env->DeleteLocalRef(filename);
	}

	ret.reserve(size);

	jni.env->DeleteLocalRef(jFilesArray);

	return ret;
}

#define JAVAVOIDSTRINGMETHOD(name)\
void name(epro::path_stringview arg) {\
jmethodID name = jnienv->GetMethodID(nativeActivity, #name, JPARAMS(JSTRING)JVOID);\
if(name == 0) assert("porting::" #name " unable to find java " #name " method" == 0);\
jstring jargs = NewJavaString(jnienv, arg);\
jnienv->CallVoidMethod(app_global->activity->clazz, name, jargs);\
jnienv->DeleteLocalRef(jargs);\
}

JAVAVOIDSTRINGMETHOD(launchWindbot)
JAVAVOIDSTRINGMETHOD(addWindbotDatabase)
JAVAVOIDSTRINGMETHOD(installUpdate)
JAVAVOIDSTRINGMETHOD(openUrl)
JAVAVOIDSTRINGMETHOD(openFile)
JAVAVOIDSTRINGMETHOD(shareFile)

void showErrorDialog(epro::stringview context, epro::stringview message) {
	jmethodID showDialog = jnienv->GetMethodID(nativeActivity, "showErrorDialog", JPARAMS(JSTRING JSTRING)JVOID);
	if(showDialog == 0)
		assert("porting::showErrorDialog unable to find java showErrorDialog method" == 0);
	jstring jcontext = NewJavaString(jnienv, context);
	jstring jmessage = NewJavaString(jnienv, message);

	error_dialog_returned = false;

	jnienv->CallVoidMethod(app_global->activity->clazz, showDialog, jcontext, jmessage);

	jnienv->DeleteLocalRef(jcontext);
	jnienv->DeleteLocalRef(jmessage);

	//keep parsing events so that the activity is drawn properly
	int Events = 0;
	android_poll_source* source = 0;
	while(!error_dialog_returned &&
		  ALooper_pollAll(-1, nullptr, &Events, (void**)&source) >= 0 &&
		  app_global->destroyRequested == 0) {
		if(source != NULL)
			source->process(app_global, source);
	}
}

void setTextToClipboard(epro::wstringview text) {
	jmethodID setClip = jnienv->GetMethodID(nativeActivity, "setClipboard", JPARAMS(JSTRING)JVOID);
	if(setClip == 0)
		assert("porting::setTextToClipboard unable to find java setClipboard method" == 0);
	jstring jargs = NewJavaString(jnienv, BufferIO::EncodeUTF8(text));

	jnienv->CallVoidMethod(app_global->activity->clazz, setClip, jargs);

	jnienv->DeleteLocalRef(jargs);
}

const wchar_t* getTextFromClipboard() {
	static std::wstring text;
	jmethodID getClip = jnienv->GetMethodID(nativeActivity, "getClipboard", JPARAMS()JSTRING);
	if(getClip == 0)
		assert("porting::getTextFromClipboard unable to find java getClipboard method" == 0);
	jstring js_clip = (jstring)jnienv->CallObjectMethod(app_global->activity->clazz, getClip);
	text = JstringtoCW(jnienv, js_clip);

	jnienv->DeleteLocalRef(js_clip);
	return text.c_str();
}

/*
 * Dual screen companion.
 * The game keeps rendering on the main display through the NativeActivity window;
 * the secondary display is a plain Android Presentation (see DualScreen.java) fed from here.
 */
namespace {

std::vector<char> readWholeFile(irr::io::IReadFile* file) {
	std::vector<char> ret;
	if(!file)
		return ret;
	const auto size = file->getSize();
	if(size > 0) {
		ret.resize(static_cast<size_t>(size));
		const auto read = file->read(ret.data(), static_cast<size_t>(size));
		ret.resize(read > 0 ? static_cast<size_t>(read) : 0);
	}
	file->drop();
	return ret;
}

// Mirrors the lookup order of ImageManager::LoadCardTexture, but returns the raw
// encoded bytes so that Java can decode them at the secondary screen's resolution.
std::vector<char> loadCardImageBytes(uint32_t code) {
	if(!ygo::mainGame || !ygo::mainGame->device)
		return {};
	auto filesystem = ygo::mainGame->device->getFileSystem();
	auto openPath = [&](epro::path_stringview path) -> irr::io::IReadFile* {
		return filesystem->createAndOpenFile({ path.data(), static_cast<irr::u32>(path.size()) });
	};
	if(ygo::gImageDownloader &&
	   ygo::gImageDownloader->GetDownloadStatus(code, ygo::imgType::ART) == ygo::ImageDownloader::downloadStatus::DOWNLOADED) {
		auto ret = readWholeFile(openPath(ygo::gImageDownloader->GetDownloadPath(code, ygo::imgType::ART)));
		if(!ret.empty())
			return ret;
	}
	for(const auto& path : ygo::mainGame->pic_dirs) {
		for(auto extension : { EPRO_TEXT(".png"), EPRO_TEXT(".jpg") }) {
			irr::io::IReadFile* file = nullptr;
			if(path == EPRO_TEXT("archives")) {
				file = ygo::Utils::FindFileInArchives(EPRO_TEXT("pics/"), epro::format(EPRO_TEXT("{}{}"), code, extension));
			} else {
				const auto filename = epro::format(EPRO_TEXT("{}{}{}"), path, code, extension);
				file = openPath(filename);
			}
			auto ret = readWholeFile(file);
			if(!ret.empty())
				return ret;
		}
	}
	return {};
}

uint32_t dual_last_code = 0;
bool dual_last_had_image = false;

void callDualVoid(const char* method) {
	porting::JniAttacher jni;
	jmethodID mid = jni.env->GetMethodID(porting::nativeActivity, method, JPARAMS()JVOID);
	if(mid == 0) {
		jni.env->ExceptionClear();
		return;
	}
	jni.env->CallVoidMethod(porting::app_global->activity->clazz, mid);
	dualCheckJava(jni.env);
}

void callDualString(const char* method, epro::wstringview text) {
	porting::JniAttacher jni;
	jmethodID mid = jni.env->GetMethodID(porting::nativeActivity, method, JPARAMS(JSTRING)JVOID);
	if(mid == 0) {
		jni.env->ExceptionClear();
		return;
	}
	jstring jtext = NewJavaString(jni.env, BufferIO::EncodeUTF8(text));
	jni.env->CallVoidMethod(porting::app_global->activity->clazz, mid, jtext);
	jni.env->DeleteLocalRef(jtext);
	dualCheckJava(jni.env);
}

}

void dualScreenShowCard(uint32_t code, epro::wstringview name, epro::wstringview info,
						epro::wstringview data, epro::wstringview setname,
						epro::wstringview passcode, epro::wstringview text) {
	// ShowCardInfo gets called repeatedly for the same card while its picture is still
	// downloading; only resend once we actually have something new to show.
	if(code == dual_last_code && dual_last_had_image)
		return;
	const auto image = loadCardImageBytes(code);
	dual_last_code = code;
	dual_last_had_image = !image.empty();

	JniAttacher jni;
	jmethodID mid = jni.env->GetMethodID(nativeActivity, "dualScreenShowCard",
										 JPARAMS(JINT JSTRING JSTRING JSTRING JSTRING JSTRING JSTRING JARRAY(JBYTE))JVOID);
	if(mid == 0) {
		jni.env->ExceptionClear();
		return;
	}
	auto jstr = [&](epro::wstringview s) { return NewJavaString(jni.env, BufferIO::EncodeUTF8(s)); };
	jstring jname = jstr(name);
	jstring jinfo = jstr(info);
	jstring jdata = jstr(data);
	jstring jsetname = jstr(setname);
	jstring jpasscode = jstr(passcode);
	jstring jtext = jstr(text);
	jbyteArray jimage = nullptr;
	if(!image.empty()) {
		jimage = jni.env->NewByteArray(static_cast<jsize>(image.size()));
		jni.env->SetByteArrayRegion(jimage, 0, static_cast<jsize>(image.size()), reinterpret_cast<const jbyte*>(image.data()));
	}
	jni.env->CallVoidMethod(app_global->activity->clazz, mid, static_cast<jint>(code),
							jname, jinfo, jdata, jsetname, jpasscode, jtext, jimage);
	dualCheckJava(jni.env);
	if(jimage)
		jni.env->DeleteLocalRef(jimage);
	jni.env->DeleteLocalRef(jtext);
	jni.env->DeleteLocalRef(jpasscode);
	jni.env->DeleteLocalRef(jsetname);
	jni.env->DeleteLocalRef(jdata);
	jni.env->DeleteLocalRef(jinfo);
	jni.env->DeleteLocalRef(jname);
}

void dualScreenClearCard() {
	dual_last_code = 0;
	dual_last_had_image = false;
	callDualVoid("dualScreenClearCard");
}

void dualScreenAddLog(epro::wstringview line) {
	callDualString("dualScreenAddLog", line);
}

void dualScreenClearLog() {
	callDualVoid("dualScreenClearLog");
}

void dualScreenAddChat(epro::wstringview line) {
	callDualString("dualScreenAddChat", line);
}

void dualScreenClearChat() {
	callDualVoid("dualScreenClearChat");
}

/*
 * Dual screen controls.
 * Every frame the game describes the buttons it currently shows (phases, card actions,
 * prompts, deck editor tools) to the companion screen, which draws its own touch-friendly
 * copies. Taps come back as indices into the same list and are turned into the exact GUI
 * event the real button would have produced.
 */
void checkBackgroundsAfterSkinChange(); // skin reloads, defined further down
void appendSettings(std::wstring& out); // the gear menu, defined further down

namespace {

enum DualGroup : int { DG_PHASE, DG_ACTION, DG_PROMPT, DG_DUEL, DG_DECK, DG_MENU };
enum DualRole : int { DR_NONE, DR_PRIMARY, DR_SECONDARY, DR_PHASE_L, DR_PHASE_R, DR_SAVE, DR_FILTER, DR_DANGER, DR_EXIT, DR_MORE, DR_SHUFFLE };
enum DualFlags : int { DF_ENABLED = 1, DF_PRESSED = 2, DF_CURRENT = 4, DF_INERT = 8, DF_TOGGLE = 16 };

struct DualControl {
	irr::gui::IGUIElement* element;
	DualGroup group;
	DualRole role;
	const wchar_t* label; // overrides the element's own text (icon-only buttons)
};

std::atomic_bool dual_active{ false };       // companion screen is showing
std::atomic_bool dual_controller{ false };   // last input came from the built-in controller
std::atomic_bool dual_nintendo{ false };
// ---- Controller settings from the companion (Settings > Controls) ----
// Each action is bound to one Android button code (0 = none). The table always comes from the
// companion: the Xbox/Nintendo scheme gives the defaults, the player's choices go on top.
enum PadAction { PA_CONFIRM, PA_CANCEL, PA_PRIMARY, PA_SECONDARY, PA_TOGGLE, PA_SHORTCUT, PA_PHASE_PREV, PA_PHASE_NEXT,
				 PA_TAB_PREV, PA_TAB_NEXT, PA_GRAVE, PA_BANISHED, PA_EXTRA, PA_HIDE_CURSOR, PA_COUNT };
// the button each action stands for in the rest of the code
constexpr int32_t pad_canonical[PA_COUNT] = { AKEYCODE_BUTTON_A, AKEYCODE_BUTTON_B, AKEYCODE_BUTTON_Y, AKEYCODE_BUTTON_X,
	AKEYCODE_BUTTON_SELECT, AKEYCODE_BUTTON_START, AKEYCODE_BUTTON_L1, AKEYCODE_BUTTON_R1, AKEYCODE_BUTTON_L2,
	AKEYCODE_BUTTON_R2, 0, 0, 0, 0 };
std::array<std::atomic_int, PA_COUNT> dual_binds{};
std::atomic_bool dual_binds_set{ false }; // until the companion sends a table, use the scheme as before
std::atomic_bool dual_capture{ false };   // "press a button" in the settings: the next press is reported, not used
std::atomic<float> dual_cursor_speed{ 1.0f }, dual_deadzone{ 0.15f };
std::atomic_int dual_snap{ 2 };           // 0 off, 1 light, 2 normal, 3 strong
std::atomic_int dual_hide_ms{ 4000 };     // 0: never hide the cursor
std::atomic_bool dual_invert_scroll{ false };     // face buttons labelled Nintendo style (A right, B bottom); Xbox by default
std::atomic_bool dual_panel{ false };        // user asked to see the game's side panel again
std::string dual_last_snapshot;

bool reallyVisible(irr::gui::IGUIElement* e) {
	return e && e->isTrulyVisible();
}

// The game is waiting for a card on the field or in hand to be clicked (no window opens):
// e.g. "activate this trigger?" -> Yes, then click the card; discard/tribute/target costs.
bool fieldSelecting() {
	auto* g = ygo::mainGame;
	if(!g || !g->dInfo.isInDuel || g->dInfo.isReplay || !reallyVisible(g->stHintMsg))
		return false;
	if(reallyVisible(g->wCardSelect) || reallyVisible(g->wQuery) || reallyVisible(g->wOptions) ||
	   reallyVisible(g->wPosSelect) || reallyVisible(g->wMessage))
		return false;
	// a card's action menu is a step of its own, except when choosing an effect to activate:
	// there it only says which card is picked, and the choices stay on the companion screen
	if(g->wCmdMenu->isVisible() && g->dInfo.curMsg != MSG_SELECT_CHAIN)
		return false;
	switch(g->dInfo.curMsg) {
		case MSG_SELECT_CHAIN: case MSG_SELECT_CARD: case MSG_SELECT_UNSELECT_CARD: case MSG_SELECT_TRIBUTE:
		case MSG_SELECT_SUM: case MSG_SELECT_COUNTER: case MSG_SELECT_PLACE: case MSG_SELECT_DISFIELD:
			return true;
		default:
			return false;
	}
}

// Choosing which effect to activate: every choice carries its action, like the cards of a pile
bool chainPicking() {
	return ygo::mainGame && ygo::mainGame->dInfo.curMsg == MSG_SELECT_CHAIN && fieldSelecting();
}

std::vector<ygo::ClientCard*> fieldChoices() {
	auto& f = ygo::mainGame->dField;
	std::vector<ygo::ClientCard*> ret;
	const auto msg = ygo::mainGame->dInfo.curMsg;
	if(msg == MSG_SELECT_PLACE || msg == MSG_SELECT_DISFIELD)
		return ret; // zones, not cards (selectable_cards still holds the previous choice)
	const auto& src = ygo::mainGame->dInfo.curMsg == MSG_SELECT_CHAIN ? f.activatable_cards : f.selectable_cards;
	for(auto* c : src)
		if(c && std::find(ret.begin(), ret.end(), c) == ret.end())
			ret.push_back(c);
	return ret;
}

// Where a card is drawn on the game screen, to click it like a finger would
bool cardScreenPos(ygo::ClientCard* c, irr::core::position2di& out) {
	auto* g = ygo::mainGame;
	if(!c || !g->camera)
		return false;
	if(c->location == LOCATION_HAND && c->hand_collision.isValid()) {
		out = c->hand_collision.getCenter();
		return true;
	}
	out = g->smgr->getSceneCollisionManager()->getScreenCoordinatesFrom3DPosition(c->curPos, g->camera);
	return out.X >= 0 && out.Y >= 0;
}

void clickScreen(irr::core::position2di p) {
	auto* g = ygo::mainGame;
	irr::SEvent ev{};
	ev.EventType = irr::EET_MOUSE_INPUT_EVENT;
	ev.MouseInput.X = p.X;
	ev.MouseInput.Y = p.Y;
	for(auto type : { irr::EMIE_MOUSE_MOVED, irr::EMIE_LMOUSE_PRESSED_DOWN, irr::EMIE_LMOUSE_LEFT_UP }) {
		ev.MouseInput.Event = type;
		ev.MouseInput.ButtonStates = type == irr::EMIE_LMOUSE_PRESSED_DOWN ? irr::EMBSM_LEFT : 0;
		g->device->postEventFromUser(ev);
	}
}

std::vector<DualControl> collectControls() {
	std::vector<DualControl> ret;
	auto* g = ygo::mainGame;
	if(!g)
		return ret;
	auto add = [&](irr::gui::IGUIElement* e, DualGroup group, DualRole role = DR_NONE, const wchar_t* label = nullptr) {
		ret.push_back({ e, group, role, label });
	};
	// Phases (DP/SP/M1 only show where we are, BP/M2/EP can be pressed)
	add(g->btnDP, DG_PHASE);
	add(g->btnSP, DG_PHASE);
	add(g->btnM1, DG_PHASE);
	add(g->btnBP, DG_PHASE, DR_PHASE_L);
	add(g->btnM2, DG_PHASE, DR_PHASE_L);
	add(g->btnEP, DG_PHASE, DR_PHASE_R);
	// Card actions
	add(g->btnActivate, DG_ACTION);
	add(g->btnSummon, DG_ACTION);
	add(g->btnSPSummon, DG_ACTION);
	add(g->btnMSet, DG_ACTION);
	add(g->btnSSet, DG_ACTION);
	add(g->btnRepos, DG_ACTION);
	add(g->btnAttack, DG_ACTION);
	add(g->btnShowList, DG_ACTION);
	add(g->btnOperation, DG_ACTION);
	add(g->btnReset, DG_ACTION);
	add(g->btnShuffle, DG_DUEL, DR_SHUFFLE);
	// Prompts
	add(g->btnYes, DG_PROMPT, DR_PRIMARY);
	add(g->btnFileSaveYes, DG_PROMPT, DR_PRIMARY);
	add(g->btnFileSaveNo, DG_PROMPT, DR_SECONDARY);
	add(g->btnNo, DG_PROMPT, DR_SECONDARY);
	add(g->btnMsgOK, DG_PROMPT, DR_PRIMARY);
	add(g->btnFirst, DG_PROMPT, DR_PRIMARY);
	add(g->btnSecond, DG_PROMPT);
	for(auto* b : g->btnOption)
		add(b, DG_PROMPT);
	add(g->btnOptionp, DG_PROMPT, DR_NONE, L"\u25C0");
	add(g->btnOptionn, DG_PROMPT, DR_NONE, L"\u25B6");
	add(g->btnOptionOK, DG_PROMPT, DR_PRIMARY);
	add(g->btnPSAU, DG_PROMPT, DR_PRIMARY, L"Attack");
	add(g->btnPSAD, DG_PROMPT, DR_NONE, L"Face-down ATK");
	add(g->btnPSDU, DG_PROMPT, DR_SECONDARY, L"Defense");
	add(g->btnPSDD, DG_PROMPT, DR_NONE, L"Set");
	add(g->btnHand[0], DG_PROMPT, DR_NONE, L"\u270C Scissors");
	add(g->btnHand[1], DG_PROMPT, DR_NONE, L"\u270A Rock");
	add(g->btnHand[2], DG_PROMPT, DR_NONE, L"\u270B Paper");
	add(g->btnSelectOK, DG_PROMPT, DR_PRIMARY);
	add(g->btnDisplayOK, DG_PROMPT, DR_PRIMARY);
	add(g->btnANNumberOK, DG_PROMPT, DR_PRIMARY);
	add(g->btnANCardOK, DG_PROMPT, DR_PRIMARY);
	add(g->btnCancelOrFinish, DG_PROMPT, DR_SECONDARY);
	// Duel extras
	add(g->btnChainIgnore, DG_DUEL);
	add(g->btnChainAlways, DG_DUEL);
	add(g->btnChainWhenAvail, DG_DUEL);
	add(g->btnRestartSingle, DG_DUEL);
	if(g->is_building)
		add(g->btnLeaveGame, DG_DECK, DR_EXIT);
	else
		add(g->btnLeaveGame, DG_DUEL);
	// Deck editor
	add(g->btnSaveDeck, DG_DECK, DR_SAVE);
	add(g->btnSaveDeckAs, DG_DECK);
	add(g->btnRenameDeck, DG_DECK);
	add(g->btnSortDeck, DG_DECK, DR_MORE);
	add(g->btnShuffleDeck, DG_DECK, DR_MORE);
	add(g->btnClearDeck, DG_DECK, DR_DANGER);
	add(g->btnDeleteDeck, DG_DECK, DR_DANGER);
	add(g->btnHandTest, DG_DECK);
	add(g->btnSideOK, DG_DECK);
	add(g->btnSideShuffle, DG_DECK);
	add(g->btnSideSort, DG_DECK);
	add(g->btnSideReload, DG_DECK);
	add(g->btnYdkeManage, DG_DECK, DR_MORE);
	add(g->btnClearFilter, DG_DECK, DR_FILTER);
	// Main menu
	add(g->btnOnlineMode, DG_MENU);
	add(g->btnLanMode, DG_MENU);
	add(g->btnSingleMode, DG_MENU);
	add(g->btnReplayMode, DG_MENU);
	add(g->btnDeckEdit, DG_MENU);
	add(g->btnModeExit, DG_MENU);
	// Safety net: any other button inside a question window (one the list above doesn't know)
	// still reaches the bottom screen, so a question can never be left without a way to answer.
	std::function<void(irr::gui::IGUIElement*)> walk = [&](irr::gui::IGUIElement* e) {
		const auto& children = e->getChildren();
		for(auto it = children.begin(); it != children.end(); ++it) {
			auto* child = *it;
			if(!child->isVisible() || child->isSubElement()) // skip the windows' own close buttons
				continue;
			if(child->getType() == irr::gui::EGUIET_BUTTON) {
				const bool known = std::any_of(ret.begin(), ret.end(), [&](const DualControl& c) { return c.element == child; });
				if(!known) {
					const wchar_t* txt = child->getText();
					const bool blank = !txt || !*txt;
					ret.push_back({ child, DG_PROMPT, DR_NONE, blank ? L"OK" : nullptr });
				}
			}
			walk(child);
		}
	};
	for(auto* w : { static_cast<irr::gui::IGUIElement*>(g->wQuery), static_cast<irr::gui::IGUIElement*>(g->wOptions),
				   static_cast<irr::gui::IGUIElement*>(g->wPosSelect), static_cast<irr::gui::IGUIElement*>(g->wFTSelect),
				   static_cast<irr::gui::IGUIElement*>(g->wMessage), static_cast<irr::gui::IGUIElement*>(g->wANNumber),
				   static_cast<irr::gui::IGUIElement*>(g->wANCard) })
		if(w && w->isVisible())
			walk(w);
	return ret;
}

// The secondary role only applies to Cancel/Finish when nothing else is asking.
bool roleApplies(const DualControl& c, const std::vector<DualControl>& all) {
	if(c.element != ygo::mainGame->btnCancelOrFinish)
		return true;
	for(const auto& o : all)
		if(o.role == DR_SECONDARY && o.element != c.element && reallyVisible(o.element))
			return false;
	return true;
}

std::wstring cleanText(const wchar_t* text) {
	std::wstring ret = text ? text : L"";
	for(auto& c : ret)
		if(c == L'\t' || c == L'\n' || c == L'\r')
			c = L' ';
	return ret;
}

/* ---- card lists: looking at a pile, and acting on its cards ---- */

// The card selection window is also used just to show cards ("View"): nothing to choose there.
bool selectIsView() {
	auto* g = ygo::mainGame;
	if(!reallyVisible(g->wCardSelect))
		return false;
	if(g->dInfo.isReplay || g->dInfo.player_type == 7)
		return true;
	switch(g->dInfo.curMsg) {
		case MSG_WAITING:
			return true;
		case MSG_SELECT_IDLECMD: case MSG_SELECT_BATTLECMD: case MSG_SELECT_CHAIN:
			return g->dField.list_command == COMMAND_LIST;
		default:
			return false; // MSG_CONFIRM_CARDS too: there the game waits for the OK
	}
}

// A list that is only being looked at is open (and is what the companion shows)
bool viewListOpen() {
	auto* g = ygo::mainGame;
	if(!g || !g->dInfo.isInDuel)
		return false;
	return reallyVisible(g->wCardSelect) ? selectIsView() : reallyVisible(g->wCardDisplay);
}

// Can a card be activated right now, straight from a list?
bool canActFromList() {
	auto* g = ygo::mainGame;
	if(g->dInfo.isReplay || g->dInfo.player_type == 7)
		return false;
	if(g->wQuery->isVisible() || g->wOptions->isVisible() || g->wPosSelect->isVisible() || g->wCardSelect->isVisible())
		return false; // another question comes first
	const auto msg = g->dInfo.curMsg;
	return msg == MSG_SELECT_IDLECMD || msg == MSG_SELECT_BATTLECMD || msg == MSG_SELECT_CHAIN;
}

constexpr uint32_t LIST_OPS = COMMAND_ACTIVATE | COMMAND_SPSUMMON | COMMAND_RESET;
constexpr int PILES = LOCATION_DECK | LOCATION_GRAVE | LOCATION_REMOVED | LOCATION_EXTRA;

int view_location = 0, view_player = 0; // the pile in the display window

// Show a pile: the only list on screen, with no action menu left over from the field
void openPileView(int location, int player) {
	auto* g = ygo::mainGame;
	if(reallyVisible(g->wCardSelect) && !selectIsView())
		return; // a real choice is open
	g->wCmdMenu->setVisible(false);
	if(reallyVisible(g->wCardSelect))
		g->wCardSelect->setVisible(false);
	if(reallyVisible(g->wCardDisplay) && view_location == location && view_player == player)
		return;
	view_location = location;
	view_player = player;
	g->dField.ShowPileDisplayCards(location, player);
}

void clickElement(irr::gui::IGUIElement* e) {
	if(!reallyVisible(e) || !e->isEnabled())
		return;
	const auto type = e->getType();
	if(type == irr::gui::EGUIET_BUTTON) {
		auto* button = static_cast<irr::gui::IGUIButton*>(e);
		if(button->isPushButton())
			button->setPressed(!button->isPressed());
	}
	irr::SEvent ev{};
	ev.EventType = irr::EET_GUI_EVENT;
	ev.GUIEvent.Caller = e;
	ev.GUIEvent.Element = nullptr;
	ev.GUIEvent.EventType = irr::gui::EGET_BUTTON_CLICKED;
	// Same path a real click takes: bubble up from the button to the game's event receiver.
	if(auto* parent = e->getParent())
		parent->OnEvent(ev);
	else
		ygo::mainGame->device->postEventFromUser(ev);
}

void closeViewList() {
	auto* g = ygo::mainGame;
	if(reallyVisible(g->wCardSelect)) {
		if(selectIsView())
			clickElement(g->btnSelectOK);
		return;
	}
	clickElement(g->btnDisplayOK);
}

// Activate / Special Summon one card of a pile, chosen in a list. It goes through the game's own
// button, which ignores presses while a window is still fading: wait for that, but not for long.
struct { ygo::ClientCard* card = nullptr; uint32_t op = 0; uint8_t msg = 0; uint32_t wait_ms = 0; } pending_op;

void queueCardOp(ygo::ClientCard* card, uint32_t op) {
	pending_op = { card, op, static_cast<uint8_t>(ygo::mainGame->dInfo.curMsg), 0 };
}

void runPendingCardOp(uint32_t delta_ms) {
	if(!pending_op.card)
		return;
	auto* g = ygo::mainGame;
	auto& f = g->dField;
	pending_op.wait_ms += delta_ms;
	if(!g->dInfo.isInDuel || g->dInfo.curMsg != pending_op.msg || !canActFromList() || pending_op.wait_ms > 1500) {
		pending_op.card = nullptr;
		return;
	}
	if(!g->fadingList.empty())
		return;
	auto* card = pending_op.card;
	const auto op = pending_op.op;
	pending_op.card = nullptr;
	// only a card that is still in the duel (never a stale pointer)
	bool found = false;
	for(int p = 0; p < 2; p++)
		for(auto* pile : { &f.deck[p], &f.grave[p], &f.remove[p], &f.extra[p], &f.hand[p], &f.mzone[p], &f.szone[p] })
			found = found || std::find(pile->begin(), pile->end(), card) != pile->end();
	if(!found || !(card->cmdFlag & op))
		return;
	g->wCardDisplay->setVisible(false);
	f.clicked_card = card;
	f.command_card = card;
	f.command_controler = card->controler;
	f.command_location = static_cast<uint16_t>(card->location);
	f.command_sequence = card->sequence;
	f.list_command = 0; // this very card, not "pick one from the pile"
	f.ShowMenu(op, 0, 0);
	clickElement(op == COMMAND_ACTIVATE ? g->btnActivate : op == COMMAND_SPSUMMON ? g->btnSPSummon : g->btnReset);
}

// One thing at a time on the companion screen: windows that make no sense together get closed
void tidyWindows() {
	auto* g = ygo::mainGame;
	auto& f = g->dField;
	if(!dual_active || !g->dInfo.isInDuel)
		return;
	if(g->wCmdMenu->isVisible()) {
		// a pile clicked on the field: open its cards, which carry their own actions
		const int loc = f.command_location;
		if((loc & PILES) && (loc != LOCATION_DECK || g->dInfo.isSingleMode) && !g->btnOperation->isVisible())
			openPileView(loc, f.command_controler);
		else if(reallyVisible(g->wCardDisplay))
			g->wCardDisplay->setVisible(false); // a card's own actions replace the list
	}
	if(g->wCardSelect->isVisible() && g->wCardDisplay->isVisible())
		g->wCardDisplay->setVisible(false);
}

void handleBack(bool soft = false); // the Back button, further down; soft: B, never exits a screen or the app
bool clickRole(DualRole role) {
	// looking at a list: a question waiting behind it must not be answered unseen
	if((role == DR_PRIMARY || role == DR_SECONDARY) && viewListOpen())
		return false;
	const auto controls = collectControls();
	for(const auto& c : controls) {
		if(c.role == role && reallyVisible(c.element) && c.element->isEnabled() && roleApplies(c, controls)) {
			clickElement(c.element);
			return true;
		}
	}
	// Nothing to answer: the first card action on Confirm (Summon, Activate), the second on X (Set)
	if(role == DR_PRIMARY || role == DR_SECONDARY) {
		int nth = role == DR_PRIMARY ? 0 : 1;
		for(const auto& c : controls) {
			if(c.group == DG_ACTION && reallyVisible(c.element) && c.element->isEnabled()) {
				if(nth-- == 0) {
					clickElement(c.element);
					return true;
				}
			}
		}
	}
	return false;
}

// Is the game asking something right now (a window, card actions, a cancellable choice)?
bool questionOpen() {
	auto* g = ygo::mainGame;
	for(auto* e : { static_cast<irr::gui::IGUIElement*>(g->wQuery), static_cast<irr::gui::IGUIElement*>(g->wOptions),
				   static_cast<irr::gui::IGUIElement*>(g->wPosSelect), static_cast<irr::gui::IGUIElement*>(g->wCardSelect),
				   static_cast<irr::gui::IGUIElement*>(g->wCardDisplay), static_cast<irr::gui::IGUIElement*>(g->wMessage),
				   static_cast<irr::gui::IGUIElement*>(g->wFileSave), static_cast<irr::gui::IGUIElement*>(g->wANNumber),
				   static_cast<irr::gui::IGUIElement*>(g->wANCard), static_cast<irr::gui::IGUIElement*>(g->wFTSelect),
				   static_cast<irr::gui::IGUIElement*>(g->btnCancelOrFinish) })
		if(reallyVisible(e))
			return true;
	return g->wCmdMenu->isVisible();
}

// A: say yes. Yes / OK / Confirm, the first card action, or Attack Position.
bool confirmQuestion() {
	auto* g = ygo::mainGame;
	if(!g || !questionOpen())
		return false;
	if(reallyVisible(g->wPosSelect)) {
		for(auto* b : { g->btnPSAU, g->btnPSAD, g->btnPSDU, g->btnPSDD })
			if(reallyVisible(b) && b->isEnabled()) {
				clickElement(b);
				return true;
			}
	}
	return clickRole(DR_PRIMARY);
}

/* ---- built-in controller: a cursor on the game screen ---- */

struct PadState {
	float lx = 0, ly = 0, rx = 0, ry = 0, hatx = 0, haty = 0;
	bool up = false, down = false, left = false, right = false;
	float cx = -1, cy = -1;   // cursor in window pixels
	float wheel_acc = 0;
	bool lmb = false, rmb = false;
	bool moving = false;
	bool hidden = false;   // cursor put away after a while or while the companion has the controller
	uint32_t idle_ms = 0;
	bool swallow_a = false, swallow_b = false; // a press used for yes/no: drop its release too
	bool grabbed = false;  // sitting on a card: drawn as a grab ring
	float grab_anim = 0;   // 0..1, the ring closing in
	// selection mode: the cursor sits on one card or zone and jumps to the next
	bool jump = false;     // selection mode is on
	bool away = false;     // put away by the player ("Hide cursor"): not even the dimmed frame
	int spot = -1;         // the card or zone it is on
	int dir = 0;           // direction the stick is held in (1 left, 2 right, 3 up, 4 down)
	float repeat_ms = 0;   // until the next jump while it stays held
	uint32_t frame_ms = 16;
	// the right stick's cursor: moves freely over the field until the left stick takes over again
	bool floating = false;
	bool landing = false;  // back to selection mode: first light up the nearest card, then move
	// pressing a stick (L3/R3) also tilts it a little: that must not count as moving it
	int guard_ms = 0;          // ignore both sticks for this long
	uint32_t since_stick = 10000; // since a stick took the controller from the bottom screen
} pad;

int32_t (*irr_input_handler)(android_app*, AInputEvent*) = nullptr;

void postMouse(irr::EMOUSE_INPUT_EVENT type) {
	auto* g = ygo::mainGame;
	if(!g || !g->device)
		return;
	irr::SEvent ev{};
	ev.EventType = irr::EET_MOUSE_INPUT_EVENT;
	ev.MouseInput.Event = type;
	ev.MouseInput.X = static_cast<irr::s32>(pad.cx);
	ev.MouseInput.Y = static_cast<irr::s32>(pad.cy);
	ev.MouseInput.ButtonStates = (pad.lmb ? irr::EMBSM_LEFT : 0) | (pad.rmb ? irr::EMBSM_RIGHT : 0);
	if(type == irr::EMIE_MOUSE_WHEEL)
		ev.MouseInput.Wheel = pad.wheel_acc > 0 ? 1.f : -1.f;
	g->device->postEventFromUser(ev);
}

// Put the cursor away: off screen, so nothing on the game screen stays "hovered" and keeps
// replacing what the companion screen is showing.
void hideCursor() {
	if(pad.hidden || pad.cx < 0)
		return;
	pad.hidden = true;
	auto* g = ygo::mainGame;
	if(!g || !g->device)
		return;
	irr::SEvent ev{};
	ev.EventType = irr::EET_MOUSE_INPUT_EVENT;
	ev.MouseInput.Event = irr::EMIE_MOUSE_MOVED;
	ev.MouseInput.X = -10000;
	ev.MouseInput.Y = -10000;
	g->device->postEventFromUser(ev);
}

void showCursor() {
	pad.idle_ms = 0;
	pad.away = false;
	if(!pad.hidden)
		return;
	pad.hidden = false;
	postMouse(irr::EMIE_MOUSE_MOVED);
}

void setControllerActive(bool active) {
	if(dual_controller.exchange(active) == active)
		return;
	if(active && pad.cx < 0) {
		const auto& size = ygo::mainGame->window_size;
		pad.cx = size.Width / 2.f;
		pad.cy = size.Height / 2.f;
	}
	JniAttacher jni;
	jmethodID mid = jni.env->GetMethodID(nativeActivity, "dualScreenController", JPARAMS(JBOOL)JVOID);
	if(mid == 0) {
		jni.env->ExceptionClear();
		return;
	}
	jni.env->CallVoidMethod(app_global->activity->clazz, mid, static_cast<jboolean>(active));
	dualCheckJava(jni.env);
}

std::atomic_bool dual_nav{ false }; // controller is on the companion screen's buttons
std::atomic_bool dual_scrolling{ false }; // the companion shows something long: the right stick scrolls it
std::atomic_bool dual_keyboard{ false }; // the companion's keyboard is open: every button types

bool nav_auto = false; // a list opened and took the controller; it goes back to the field afterwards

void setNavActive(bool active) {
	if(active) {
		hideCursor();
		pad.lmb = pad.rmb = false; // a button held across the switch must not stay down on the field
	} else {
		nav_auto = false;
	}
	if(dual_nav.exchange(active) == active)
		return;
	if(!active && pad.jump && dual_controller)
		showCursor(); // back on the card it was on
	callDualString("dualScreenNav", active ? L"on" : L"off");
}

// A stick was moved: the field has the controller
void stickTakesOver() {
	if(dual_nav)
		pad.since_stick = 0;
	setNavActive(false);
}

bool askCompanionBack(bool soft = false); // further down

// With the controller on a list below, B closes it or presses its Cancel / Finish button.
// What B would do there, for the hint on the companion screen (empty: nothing to go back from).
std::wstring navBackLabel() {
	auto* g = ygo::mainGame;
	if(!g || !g->dInfo.isInDuel)
		return L"";
	if(viewListOpen())
		return L"Close";
	if(fieldSelecting()) {
		if(reallyVisible(g->btnCancelOrFinish) && g->btnCancelOrFinish->isEnabled())
			return cleanText(g->btnCancelOrFinish->getText());
		return chainPicking() && !g->dField.chain_forced ? L"Cancel" : L"";
	}
	if(!reallyVisible(g->wCardSelect) && !reallyVisible(g->wOptions))
		return L"";
	if(reallyVisible(g->btnCancelOrFinish) && g->btnCancelOrFinish->isEnabled())
		return cleanText(g->btnCancelOrFinish->getText());
	const auto msg = g->dInfo.curMsg;
	if(reallyVisible(g->wOptions) && (msg == MSG_SELECT_IDLECMD || msg == MSG_SELECT_BATTLECMD))
		return L"Back"; // picking which effect to use: nothing sent yet
	return L"";
}

bool navBack() {
	auto* g = ygo::mainGame;
	if(!g || !g->dInfo.isInDuel)
		return false;
	if(askCompanionBack(true)) // its full card view, or the card picked in a list
		return true;
	if(navBackLabel().empty())
		return false;
	if(viewListOpen())
		closeViewList();
	else if(reallyVisible(g->btnCancelOrFinish))
		clickElement(g->btnCancelOrFinish);
	else
		g->dField.CancelOrFinish();
	return true;
}

// A list that opens takes the controller; once it's gone the cursor is back where it was
void updateAutoNav(uint32_t delta_ms) {
	auto* g = ygo::mainGame;
	static bool was_open = false;
	static uint32_t closed_ms = 0;
	const bool open = dual_active && g->dInfo.isInDuel && !dual_panel &&
		(viewListOpen() || reallyVisible(g->wCardSelect) || reallyVisible(g->wOptions) || chainPicking());
	if(open) {
		closed_ms = 0;
		if(!was_open && dual_controller && !dual_nav) {
			setNavActive(true);
			nav_auto = true;
		}
		was_open = true;
		return;
	}
	if(!was_open)
		return;
	closed_ms += delta_ms; // the next question often follows right away: don't flicker in between
	if(closed_ms < 250 && g->dInfo.isInDuel)
		return;
	was_open = false;
	if(nav_auto && dual_nav)
		setNavActive(false);
	nav_auto = false;
}

void handlePadButton(int32_t keycode, bool down) {
	setControllerActive(true);
	const bool stick_click = keycode == AKEYCODE_BUTTON_THUMBL || keycode == AKEYCODE_BUTTON_THUMBR;
	if(stick_click)
		pad.guard_ms = down ? 400 : 200;
	const bool dpad = keycode == AKEYCODE_DPAD_UP || keycode == AKEYCODE_DPAD_DOWN || keycode == AKEYCODE_DPAD_LEFT ||
		keycode == AKEYCODE_DPAD_RIGHT || keycode == AKEYCODE_DPAD_CENTER;
	// Settings > Controls is waiting for a button: report it and do nothing else
	if(dual_capture && !dpad) {
		if(down) {
			dual_capture = false;
			callDualString("dualScreenCaptured", epro::to_wstring(keycode));
		}
		return;
	}
	if(dual_binds_set && !dpad) {
		// the player's bindings: find the action on this button
		int action = -1;
		for(int a = 0; a < PA_COUNT; a++)
			if(dual_binds[a] == keycode)
				action = a;
		if(action < 0) {
			// Without an action of their own, Select and the other stick switch screens too
			const int toggle = dual_binds[PA_TOGGLE];
			const bool on_stick = toggle == AKEYCODE_BUTTON_THUMBL || toggle == AKEYCODE_BUTTON_THUMBR;
			if(keycode != AKEYCODE_BUTTON_SELECT && !(stick_click && on_stick))
				return; // unbound button
			action = PA_TOGGLE;
		}
		if(pad_canonical[action] == 0) { // actions of their own
			if(down && ygo::mainGame && ygo::mainGame->dInfo.isInDuel) {
				switch(action) {
					case PA_GRAVE: dualScreenOpenPile(LOCATION_GRAVE); break;
					case PA_BANISHED: dualScreenOpenPile(LOCATION_REMOVED); break;
					case PA_EXTRA: dualScreenOpenPile(LOCATION_EXTRA); break;
					default: break;
				}
			}
			if(down && action == PA_HIDE_CURSOR) {
				hideCursor();
				pad.away = true;
			}
			return;
		}
		keycode = pad_canonical[action];
	} else if(dual_nintendo) {
		// Android reports buttons by position (Xbox style: A = bottom, B = right, X = left, Y = top).
		// On Nintendo-labelled pads like the Duo's, go by the printed letters instead.
		switch(keycode) {
			case AKEYCODE_BUTTON_A: keycode = AKEYCODE_BUTTON_B; break;
			case AKEYCODE_BUTTON_B: keycode = AKEYCODE_BUTTON_A; break;
			case AKEYCODE_BUTTON_X: keycode = AKEYCODE_BUTTON_Y; break;
			case AKEYCODE_BUTTON_Y: keycode = AKEYCODE_BUTTON_X; break;
			default: break;
		}
	}
	// Keyboard open on the companion screen: all buttons belong to it
	if(dual_active && dual_keyboard) {
		if(!down || (stick_click && keycode == AKEYCODE_BUTTON_SELECT)) // Select is Space, a stick isn't
			return;
		const wchar_t* cmd = nullptr;
		switch(keycode) {
			case AKEYCODE_DPAD_UP: cmd = L"up"; break;
			case AKEYCODE_DPAD_DOWN: cmd = L"down"; break;
			case AKEYCODE_DPAD_LEFT: cmd = L"left"; break;
			case AKEYCODE_DPAD_RIGHT: cmd = L"right"; break;
			case AKEYCODE_BUTTON_A: case AKEYCODE_DPAD_CENTER: cmd = L"press"; break;
			case AKEYCODE_BUTTON_B: cmd = L"kb:backspace"; break;
			case AKEYCODE_BUTTON_X: cmd = L"kb:cancel"; break;
			case AKEYCODE_BUTTON_Y: case AKEYCODE_BUTTON_START: cmd = L"kb:enter"; break;
			case AKEYCODE_BUTTON_L1: cmd = L"kb:left"; break;
			case AKEYCODE_BUTTON_R1: cmd = L"kb:right"; break;
			case AKEYCODE_BUTTON_L2: cmd = L"kb:page"; break;
			case AKEYCODE_BUTTON_R2: cmd = L"kb:shift"; break;
			case AKEYCODE_BUTTON_SELECT: cmd = L"kb:space"; break;
			default: break;
		}
		if(cmd)
			callDualString("dualScreenNav", cmd);
		return;
	}
	// With the companion screen up, the D-pad drives its buttons and the left stick the
	// cursor on the game screen; whichever was used last decides what A/B/X do.
	if(dual_active) {
		const bool nav_key = keycode == AKEYCODE_DPAD_UP || keycode == AKEYCODE_DPAD_DOWN ||
							 keycode == AKEYCODE_DPAD_LEFT || keycode == AKEYCODE_DPAD_RIGHT;
		if(nav_key) {
			if(down) {
				setNavActive(true);
				callDualString("dualScreenNav", keycode == AKEYCODE_DPAD_UP ? L"up" : keycode == AKEYCODE_DPAD_DOWN ? L"down"
											   : keycode == AKEYCODE_DPAD_LEFT ? L"left" : L"right");
			}
			return;
		}
		switch(keycode) {
			case AKEYCODE_BUTTON_A:
			case AKEYCODE_DPAD_CENTER:
				if(dual_nav) {
					if(down) callDualString("dualScreenNav", L"press");
					else pad.swallow_a = false;
					return;
				}
				// A answers yes when something is asked (confirm, summon, activate, OK)
				if(down && confirmQuestion()) {
					pad.swallow_a = true;
					return;
				}
				if(!down && pad.swallow_a) {
					pad.swallow_a = false;
					return;
				}
				break;
			case AKEYCODE_BUTTON_B:
				// On the bottom screen B only ever goes back or cancels; it never leaves that screen
				// (that's PA_TOGGLE). With nothing to go back from it does nothing.
				if(dual_nav) {
					pad.swallow_b = down; // what it closes may hand the controller back before the release
					if(!down || navBack() || !ygo::mainGame || (ygo::mainGame->dInfo.isInDuel && !questionOpen()))
						return;
				}
				// B answers no / cancels when something is asked, and steps back in the menus
				// (never leaving the deck editor or quitting; in duels and the editor it stays a right click)
				if(down && ygo::mainGame && (dual_nav || questionOpen() || (!ygo::mainGame->dInfo.isInDuel && !ygo::mainGame->is_building))) {
					pad.swallow_b = true;
					auto* g = ygo::mainGame;
					if(reallyVisible(g->wPosSelect)) { // position choice: B is Defense
						for(auto* b : { g->btnPSDU, g->btnPSDD })
							if(reallyVisible(b) && b->isEnabled()) {
								clickElement(b);
								return;
							}
					}
					handleBack(true);
					return;
				}
				if(!down && pad.swallow_b) {
					pad.swallow_b = false;
					return;
				}
				break;
			case AKEYCODE_BUTTON_X:
				if(dual_nav) {
					if(down) callDualString("dualScreenNav", L"hold");
					return;
				}
				break;
			case AKEYCODE_BUTTON_L2:
				if(down) callDualString("dualScreenNav", L"tabprev");
				return;
			case AKEYCODE_BUTTON_R2:
				if(down) callDualString("dualScreenNav", L"tabnext");
				return;
			case AKEYCODE_BUTTON_SELECT:
				// switch between the field and the buttons below. Pressing a stick may have tilted it
				// just before: then it already left the bottom screen, which is what was asked for
				if(down) setNavActive(!(dual_nav || (stick_click && pad.since_stick < 300)));
				return;
			case AKEYCODE_BUTTON_START:
				if(down) callDualString("dualScreenNav", L"start");
				return;
			default:
				break;
		}
	}
	if(down && (keycode == AKEYCODE_BUTTON_A || keycode == AKEYCODE_BUTTON_B || keycode == AKEYCODE_DPAD_CENTER))
		showCursor(); // a click on the field brings the cursor back where it was
	switch(keycode) {
		case AKEYCODE_DPAD_UP: pad.up = down; break;
		case AKEYCODE_DPAD_DOWN: pad.down = down; break;
		case AKEYCODE_DPAD_LEFT: pad.left = down; break;
		case AKEYCODE_DPAD_RIGHT: pad.right = down; break;
		case AKEYCODE_BUTTON_A:
		case AKEYCODE_DPAD_CENTER:
			pad.lmb = down;
			postMouse(down ? irr::EMIE_LMOUSE_PRESSED_DOWN : irr::EMIE_LMOUSE_LEFT_UP);
			break;
		case AKEYCODE_BUTTON_B:
			pad.rmb = down;
			postMouse(down ? irr::EMIE_RMOUSE_PRESSED_DOWN : irr::EMIE_RMOUSE_LEFT_UP);
			break;
		case AKEYCODE_BUTTON_Y:
			if(down) clickRole(DR_PRIMARY);
			break;
		case AKEYCODE_BUTTON_X:
			if(down) clickRole(DR_SECONDARY);
			break;
		case AKEYCODE_BUTTON_L1:
			if(down) clickRole(DR_PHASE_L);
			break;
		case AKEYCODE_BUTTON_R1:
			if(down) clickRole(DR_PHASE_R);
			break;
		case AKEYCODE_BUTTON_SELECT:
			if(down) callDualVoid("dualScreenNextTab");
			break;
		default: break;
	}
}

// The handheld's Back button: close what's on top, step back, or (on the main menu,
// pressed twice) quit. The companion screen gets the first say (its keyboard, full card
// view, pickers, the deck editor's unsaved-changes guard).
// soft: only close what is open, never offer to leave (B rather than Android's Back)
bool askCompanionBack(bool soft) {
	if(!dual_active)
		return false;
	JniAttacher jni;
	jmethodID mid = jni.env->GetMethodID(nativeActivity, "dualScreenBack", JPARAMS(JBOOL)JBOOL);
	if(mid == 0) {
		jni.env->ExceptionClear();
		return false;
	}
	const bool handled = jni.env->CallBooleanMethod(app_global->activity->clazz, mid, static_cast<jboolean>(soft)) != 0;
	return dualCheckJava(jni.env) && handled;
}

void handleBack(bool soft) {
	auto* g = ygo::mainGame;
	if(!g)
		return;
	if(dual_keyboard) {
		callDualString("dualScreenNav", L"kb:cancel");
		return;
	}
	if(askCompanionBack(soft))
		return;
	if(viewListOpen()) { // before any question behind it
		closeViewList();
		return;
	}
	auto press = [](irr::gui::IGUIElement* e) {
		if(reallyVisible(e) && e->isEnabled()) {
			clickElement(e);
			return true;
		}
		return false;
	};
	// questions first: "No" / "OK"
	if(press(g->btnNo) || press(g->btnMsgOK) || press(g->btnDisplayOK) || press(g->btnFileSaveNo))
		return;
	if(reallyVisible(g->gSettings.window)) {
		g->HideElement(g->gSettings.window);
		return;
	}
	if(g->dInfo.isInDuel) {
		if(reallyVisible(g->wCmdMenu)) {
			g->wCmdMenu->setVisible(false);
			return;
		}
		// cancel the current selection, like a right click
		if(press(g->btnCancelOrFinish))
			return;
		pad.rmb = true;
		postMouse(irr::EMIE_RMOUSE_PRESSED_DOWN);
		pad.rmb = false;
		postMouse(irr::EMIE_RMOUSE_LEFT_UP);
		return;
	}
	if(g->is_building) {
		for(auto* w : { static_cast<irr::gui::IGUIElement*>(g->wCategories), static_cast<irr::gui::IGUIElement*>(g->wLinkMarks) }) {
			if(reallyVisible(w)) {
				g->HideElement(w);
				return;
			}
		}
		if(!soft)
			press(g->btnLeaveGame); // Exit (the companion already asked about unsaved changes)
		return;
	}
	// menus: each window's own Cancel / back
	if(press(g->btnHostPrepCancel) || press(g->btnHostCancel) || press(g->btnJoinCancel) || press(g->btnJoinCancel2) ||
	   press(g->btnReplayCancel) || press(g->btnSinglePlayCancel))
		return;
	if(reallyVisible(g->wMainMenu) && !soft) {
		static uint64_t last = 0;
		const uint64_t now = g->device->getTimer()->getRealTime();
		if(now - last < 2000) {
			press(g->btnModeExit);
			return;
		}
		last = now;
		callDualString("dualScreenNav", L"toast:Press Back again to exit");
	}
}

bool isPadKey(int32_t keycode) {
	if(keycode >= AKEYCODE_BUTTON_1 && keycode <= AKEYCODE_BUTTON_16)
		return true;
	switch(keycode) {
		case AKEYCODE_BUTTON_C: case AKEYCODE_BUTTON_Z: case AKEYCODE_BUTTON_MODE:
		case AKEYCODE_DPAD_UP: case AKEYCODE_DPAD_DOWN: case AKEYCODE_DPAD_LEFT: case AKEYCODE_DPAD_RIGHT:
		case AKEYCODE_DPAD_CENTER: case AKEYCODE_BUTTON_A: case AKEYCODE_BUTTON_B: case AKEYCODE_BUTTON_X:
		case AKEYCODE_BUTTON_Y: case AKEYCODE_BUTTON_L1: case AKEYCODE_BUTTON_R1: case AKEYCODE_BUTTON_L2:
		case AKEYCODE_BUTTON_R2: case AKEYCODE_BUTTON_THUMBL: case AKEYCODE_BUTTON_THUMBR:
		case AKEYCODE_BUTTON_START: case AKEYCODE_BUTTON_SELECT:
			return true;
		default:
			return false;
	}
}

int32_t gamepadInputHook(android_app* app, AInputEvent* event) {
	const auto source = AInputEvent_getSource(event);
	const auto type = AInputEvent_getType(event);
	const bool fromPad = (source & (AINPUT_SOURCE_GAMEPAD | AINPUT_SOURCE_JOYSTICK | AINPUT_SOURCE_DPAD)) != 0;
	if(ygo::mainGame) {
		if(type == AINPUT_EVENT_TYPE_KEY && AKeyEvent_getKeyCode(event) == AKEYCODE_BACK &&
		   (source & AINPUT_SOURCE_MOUSE) != AINPUT_SOURCE_MOUSE) {
			// act on release, once
			if(AKeyEvent_getAction(event) == AKEY_EVENT_ACTION_UP)
				handleBack();
			return 1;
		}
		if(type == AINPUT_EVENT_TYPE_KEY && fromPad && isPadKey(AKeyEvent_getKeyCode(event))) {
			const auto action = AKeyEvent_getAction(event);
			const auto key = AKeyEvent_getKeyCode(event);
			const bool dpad = key == AKEYCODE_DPAD_UP || key == AKEYCODE_DPAD_DOWN || key == AKEYCODE_DPAD_LEFT || key == AKEYCODE_DPAD_RIGHT;
			// holding a D-pad direction keeps moving through the companion's buttons
			if(action == AKEY_EVENT_ACTION_DOWN && (AKeyEvent_getRepeatCount(event) == 0 || (dpad && dual_active)))
				handlePadButton(key, true);
			else if(action == AKEY_EVENT_ACTION_UP)
				handlePadButton(AKeyEvent_getKeyCode(event), false);
			return 1;
		}
		if(type == AINPUT_EVENT_TYPE_MOTION && (source & AINPUT_SOURCE_JOYSTICK) == AINPUT_SOURCE_JOYSTICK) {
			pad.lx = AMotionEvent_getAxisValue(event, AMOTION_EVENT_AXIS_X, 0);
			pad.ly = AMotionEvent_getAxisValue(event, AMOTION_EVENT_AXIS_Y, 0);
			pad.rx = AMotionEvent_getAxisValue(event, AMOTION_EVENT_AXIS_Z, 0);
			pad.ry = AMotionEvent_getAxisValue(event, AMOTION_EVENT_AXIS_RZ, 0);
			const float old_hatx = pad.hatx, old_haty = pad.haty;
			pad.hatx = AMotionEvent_getAxisValue(event, AMOTION_EVENT_AXIS_HAT_X, 0);
			pad.haty = AMotionEvent_getAxisValue(event, AMOTION_EVENT_AXIS_HAT_Y, 0);
			// analog L2/R2: treat crossing half way as a press
			{
				static float old_l2 = 0.f, old_r2 = 0.f;
				const float l2 = std::max(AMotionEvent_getAxisValue(event, AMOTION_EVENT_AXIS_LTRIGGER, 0),
										  AMotionEvent_getAxisValue(event, AMOTION_EVENT_AXIS_BRAKE, 0));
				const float r2 = std::max(AMotionEvent_getAxisValue(event, AMOTION_EVENT_AXIS_RTRIGGER, 0),
										  AMotionEvent_getAxisValue(event, AMOTION_EVENT_AXIS_GAS, 0));
				if(l2 > 0.5f && old_l2 <= 0.5f) handlePadButton(AKEYCODE_BUTTON_L2, true);
				if(r2 > 0.5f && old_r2 <= 0.5f) handlePadButton(AKEYCODE_BUTTON_R2, true);
				old_l2 = l2;
				old_r2 = r2;
			}
			// some pads report the D-pad as a hat: turn new presses into D-pad keys
			if(dual_active) {
				if(pad.hatx < -0.5f && old_hatx >= -0.5f) handlePadButton(AKEYCODE_DPAD_LEFT, true);
				if(pad.hatx > 0.5f && old_hatx <= 0.5f) handlePadButton(AKEYCODE_DPAD_RIGHT, true);
				if(pad.haty < -0.5f && old_haty >= -0.5f) handlePadButton(AKEYCODE_DPAD_UP, true);
				if(pad.haty > 0.5f && old_haty <= 0.5f) handlePadButton(AKEYCODE_DPAD_DOWN, true);
			}
			if(std::abs(pad.lx) > 0.25f || std::abs(pad.ly) > 0.25f || std::abs(pad.ry) > 0.25f || std::abs(pad.rx) > 0.25f ||
			   std::abs(pad.hatx) > 0.5f || std::abs(pad.haty) > 0.5f)
				setControllerActive(true);
			return 1;
		}
		if(type == AINPUT_EVENT_TYPE_MOTION && (source & AINPUT_SOURCE_TOUCHSCREEN) == AINPUT_SOURCE_TOUCHSCREEN) {
			setControllerActive(false);
			setNavActive(false);
		}
	}
	return irr_input_handler ? irr_input_handler(app, event) : 0;
}

// When the stick is let go near a card, the cursor settles on it: fewer tiny corrections.
// The middle of the card nearest to (x, y) within radius, or (-1, -1).
irr::core::position2di nearestCardPoint(float x, float y, float radius) {
	auto* g = ygo::mainGame;
	irr::core::position2di target(-1, -1);
	if(!g || !g->dInfo.isInDuel || !g->camera)
		return target;
	auto& f = g->dField;
	auto* coll = g->smgr->getSceneCollisionManager();
	float best = radius * radius;
	auto consider = [&](irr::core::position2di p) {
		const float dx = p.X - x, dy = p.Y - y;
		const float d = dx * dx + dy * dy;
		if(d < best) {
			best = d;
			target = p;
		}
	};
	auto field_card = [&](ygo::ClientCard* c) {
		if(c)
			consider(coll->getScreenCoordinatesFrom3DPosition(c->curPos, g->camera));
	};
	for(int p = 0; p < 2; p++) {
		for(auto* c : f.hand[p])
			if(c && c->hand_collision.isValid())
				consider(c->hand_collision.getCenter());
		for(auto* c : f.mzone[p])
			field_card(c);
		for(auto* c : f.szone[p])
			field_card(c);
		for(auto* pile : { &f.deck[p], &f.grave[p], &f.remove[p], &f.extra[p] })
			if(!pile->empty())
				field_card(pile->back());
	}
	return target;
}

// Stick let go: jump onto the nearest card (generous reach)
void snapCursorToCard() {
	auto* g = ygo::mainGame;
	if(!g)
		return;
	if(dual_snap == 0)
		return;
	const float reach = dual_snap == 1 ? 10.f : dual_snap == 3 ? 4.f : 6.f;
	const auto target = nearestCardPoint(pad.cx, pad.cy, g->window_size.Height / reach);
	if(target.X < 0)
		return;
	if(!pad.grabbed)
		pad.grab_anim = 0;
	pad.grabbed = true;
	pad.cx = static_cast<float>(target.X);
	pad.cy = static_cast<float>(target.Y);
	postMouse(irr::EMIE_MOUSE_MOVED);
}

// While moving: cards pull the cursor in and hold it a little, like a magnet
void magnetCursor(float tilt, uint32_t delta_ms) {
	auto* g = ygo::mainGame;
	const float h = static_cast<float>(g->window_size.Height);
	const int snap = dual_snap;
	if(snap == 0) {
		pad.grabbed = false;
		return;
	}
	const auto target = nearestCardPoint(pad.cx, pad.cy, h / (snap == 1 ? 16.f : snap == 3 ? 7.f : 11.f));
	if(target.X < 0) {
		pad.grabbed = false;
		return;
	}
	// a hard push (full tilt) breaks free; gentle moves get pulled to the card's middle
	const float pull = std::max(0.f, 1.f - tilt) * (snap == 1 ? 0.009f : snap == 3 ? 0.03f : 0.018f) * delta_ms;
	pad.cx += (target.X - pad.cx) * std::min(1.f, pull);
	pad.cy += (target.Y - pad.cy) * std::min(1.f, pull);
	const float dx = target.X - pad.cx, dy = target.Y - pad.cy;
	const bool close = dx * dx + dy * dy < (h / 40.f) * (h / 40.f);
	if(close && !pad.grabbed)
		pad.grab_anim = 0;
	pad.grabbed = close;
}

/* ---- selection mode: the cursor jumps between the cards and zones of the field ---- */

using Quad = std::array<irr::core::vector2df, 4>; // top left, top right, bottom right, bottom left
struct FieldSpot {
	int id;                       // player, location and sequence
	irr::core::vector2df point;   // where a click lands on it
	Quad quad;                    // its outline on screen
	bool empty;
};
FieldSpot pad_target{ -1, {}, {}, true };

constexpr int spotId(int player, int location, int sequence) {
	return (player << 28) | (location << 8) | sequence;
}

bool toScreen(const irr::core::vector3df& pos, irr::core::vector2df& out) {
	auto* g = ygo::mainGame;
	const auto p = g->smgr->getSceneCollisionManager()->getScreenCoordinatesFrom3DPosition(pos, g->camera);
	out.set(static_cast<float>(p.X), static_cast<float>(p.Y));
	return p.X > -5000 && p.Y > -5000;
}

// Same corner order for every card, however it is turned, so the frame never twists on its way
void sortCorners(Quad& q) {
	const auto mid = (q[0] + q[1] + q[2] + q[3]) * 0.25f;
	std::sort(q.begin(), q.end(), [&](const irr::core::vector2df& a, const irr::core::vector2df& b) {
		return std::atan2(a.Y - mid.Y, a.X - mid.X) < std::atan2(b.Y - mid.Y, b.X - mid.X);
	});
}

bool cardQuad(const ygo::ClientCard* c, Quad& q) {
	const float scale = dualScreenCardScale(c);
	for(int i = 0; i < 4; i++) {
		auto v = ygo::matManager.vCardFront[i].Pos;
		v.X *= scale;
		v.Y *= scale;
		c->mTransform.transformVect(v);
		if(!toScreen(v, q[i]))
			return false;
	}
	sortCorners(q);
	return true;
}

std::vector<FieldSpot> fieldSpots() {
	auto* g = ygo::mainGame;
	auto& f = g->dField;
	auto& mat = ygo::matManager;
	std::vector<FieldSpot> spots;
	// Hands: cards overlap when there are many, so aim at a part of the card that isn't covered
	for(int p = 0; p < 2; p++) {
		const auto& hand = f.hand[p];
		auto hit = [&](const irr::core::position2di& at) -> const ygo::ClientCard* { // as the game decides it
			if(p == 0) {
				for(auto it = hand.rbegin(); it != hand.rend(); ++it)
					if((*it)->hand_collision.isPointInside(at))
						return *it;
			} else {
				for(auto* c : hand)
					if(c->hand_collision.isPointInside(at))
						return c;
			}
			return nullptr;
		};
		for(size_t i = 0; i < hand.size(); i++) {
			const auto* c = hand[i];
			if(!c)
				continue;
			const auto& box = c->hand_collision;
			auto at = box.getCenter();
			for(int step = 1; step <= 9 && hit(at) != c; step++)
				for(int side : { -1, 1 }) {
					const irr::core::position2di there(box.getCenter().X + side * step * box.getWidth() / 20, box.getCenter().Y);
					if(hit(there) == c) {
						at = there;
						break;
					}
				}
			FieldSpot s{ spotId(p, LOCATION_HAND, static_cast<int>(i)), { static_cast<float>(at.X), static_cast<float>(at.Y) }, {}, false };
			if(cardQuad(c, s.quad))
				spots.push_back(s);
		}
	}
	auto zone = [&](int p, int location, int sequence, const std::array<irr::core::vector3df, 4>& corners, const ygo::ClientCard* card) {
		FieldSpot s{ spotId(p, location, sequence), {}, {}, card == nullptr };
		const auto mid = (corners[0] + corners[1] + corners[2] + corners[3]) * 0.25f;
		if(!toScreen(mid, s.point) || s.point.X < 0 || s.point.Y < 0)
			return;
		if(!card || !cardQuad(card, s.quad)) {
			for(int i = 0; i < 4; i++)
				if(!toScreen(corners[i], s.quad[i]))
					return;
			sortCorners(s.quad);
		}
		spots.push_back(s);
	};
	auto quad = [](const irr::video::S3DVertex* v) {
		return std::array<irr::core::vector3df, 4>{ v[0].Pos, v[1].Pos, v[2].Pos, v[3].Pos };
	};
	auto top = [](const std::vector<ygo::ClientCard*>& pile) -> const ygo::ClientCard* { return pile.empty() ? nullptr : pile.back(); };
	const bool three_columns = g->dInfo.HasFieldFlag(DUEL_3_COLUMNS_FIELD);
	const bool separate_pzones = g->dInfo.HasFieldFlag(DUEL_SEPARATE_PZONE);
	for(int p = 0; p < 2; p++) {
		for(int i = three_columns ? 1 : 0; i < (three_columns ? 4 : 5); i++) {
			zone(p, LOCATION_MZONE, i, quad(mat.vFieldMzone[p][i]), f.mzone[p][i]);
			zone(p, LOCATION_SZONE, i, quad(mat.getSzone()[p][i]), f.szone[p][i]);
		}
		zone(p, LOCATION_SZONE, 5, quad(mat.getSzone()[p][5]), f.szone[p][5]);
		if(separate_pzones)
			for(int i = 6; i < 8; i++)
				zone(p, LOCATION_SZONE, i, quad(mat.getSzone()[p][i]), f.szone[p][i]);
		zone(p, LOCATION_DECK, 0, quad(mat.getDeck()[p]), top(f.deck[p]));
		zone(p, LOCATION_GRAVE, 0, quad(mat.getGrave()[p]), top(f.grave[p]));
		zone(p, LOCATION_REMOVED, 0, quad(mat.getRemove()[p]), top(f.remove[p]));
		zone(p, LOCATION_EXTRA, 0, quad(mat.getExtra()[p]), top(f.extra[p]));
		if(f.skills[p])
			zone(p, LOCATION_SKILL, 0, quad(mat.getSkill()[p]), f.skills[p]);
	}
	// the two Extra Monster Zones are shared: whoever has a monster there
	if(g->dInfo.HasFieldFlag(DUEL_EMZONE))
		for(int i = 5; i < 7; i++) {
			const auto* c = f.mzone[0][i] ? f.mzone[0][i] : f.mzone[1][11 - i];
			zone(0, LOCATION_MZONE, i, quad(mat.vFieldMzone[0][i]), c);
		}
	if(f.conti_act) {
		const auto& v = mat.vFieldContiAct[three_columns ? 1 : 0];
		zone(0, POSITION_HINT, 0, { v[0], v[1], v[2], v[3] }, nullptr);
	}
	return spots;
}

// Selection mode needs a duel and nothing else to point at on the game screen
bool jumpWanted() {
	auto* g = ygo::mainGame;
	if(!g->dInfo.isInDuel || !dual_active || dual_panel || dual_snap == 0 || !g->camera ||
	   g->dInfo.isReplay || g->dInfo.player_type == 7)
		return false;
	for(auto* e : { static_cast<irr::gui::IGUIElement*>(g->wANNumber), static_cast<irr::gui::IGUIElement*>(g->wANCard),
				   static_cast<irr::gui::IGUIElement*>(g->wANAttribute), static_cast<irr::gui::IGUIElement*>(g->wANRace),
				   static_cast<irr::gui::IGUIElement*>(g->gSettings.window), static_cast<irr::gui::IGUIElement*>(g->wHand),
				   static_cast<irr::gui::IGUIElement*>(g->wFileSave) })
		if(reallyVisible(e))
			return false;
	const auto& children = g->env->getRootGUIElement()->getChildren();
	for(auto it = children.begin(); it != children.end(); ++it) {
		const auto type = (*it)->getType();
		if((*it)->isVisible() && (type == irr::gui::EGUIET_MESSAGE_BOX || type == irr::gui::EGUIET_MODAL_SCREEN))
			return false;
	}
	return true;
}

// The way back: moving up out of the hand and down again returns to the same card
std::vector<std::pair<int, int>> pad_trail; // {spot left, direction taken}

const FieldSpot* nextSpot(const std::vector<FieldSpot>& spots, const FieldSpot& from, int dir) {
	const int opposite = dir == 1 ? 2 : dir == 2 ? 1 : dir == 3 ? 4 : 3;
	if(!pad_trail.empty() && pad_trail.back().second == opposite) {
		const int id = pad_trail.back().first;
		pad_trail.pop_back();
		for(const auto& s : spots)
			if(s.id == id)
				return &s;
	}
	const FieldSpot* best = nullptr;
	// straight ahead first; if there's nothing, anything on that side
	for(float cone : { 1.6f, 12.f }) {
		float best_score = 1e9f;
		for(const auto& s : spots) {
			if(s.id == from.id)
				continue;
			const float dx = s.point.X - from.point.X, dy = s.point.Y - from.point.Y;
			const float along = dir == 1 ? -dx : dir == 2 ? dx : dir == 3 ? -dy : dy;
			const float across = std::abs(dir <= 2 ? dy : dx);
			if(along < 4.f || across > along * cone)
				continue;
			const float score = along + 2.2f * across;
			if(score < best_score) {
				best_score = score;
				best = &s;
			}
		}
		if(best)
			break;
	}
	if(best) {
		if(!pad_trail.empty() && (pad_trail.back().second <= 2) != (dir <= 2))
			pad_trail.clear(); // turned a corner: the old way back no longer applies
		pad_trail.emplace_back(from.id, dir);
		if(pad_trail.size() > 12)
			pad_trail.erase(pad_trail.begin());
	}
	return best;
}

// The card or zone under the free cursor gets the frame, so it's clear what A would press
void markFloatingSpot() {
	auto inside = [](const Quad& q) {
		for(int i = 0; i < 4; i++) {
			const auto& a = q[i];
			const auto& b = q[(i + 1) % 4];
			if((b.X - a.X) * (pad.cy - a.Y) - (b.Y - a.Y) * (pad.cx - a.X) < 0)
				return false;
		}
		return true;
	};
	const FieldSpot* found = nullptr;
	const auto spots = fieldSpots(); // the hands come first in the list
	for(const auto& s : spots) {
		if(!inside(s.quad))
			continue;
		const bool hand = ((s.id >> 8) & 0xfffff) == LOCATION_HAND;
		if(!found || (hand && (s.id >> 28) == 0)) // in the player's hand the later card is on top
			found = &s;
	}
	if(found)
		pad_target = *found;
	else
		pad_target.id = -1;
}

void updateSelection(uint32_t delta_ms) {
	const auto spots = fieldSpots();
	if(spots.empty())
		return;
	const FieldSpot* cur = nullptr;
	for(const auto& s : spots)
		if(s.id == pad.spot)
			cur = &s;
	if(!cur) {
		// first time: the first card in hand. Later (the card left): whatever is closest
		if(pad.spot == -1)
			for(const auto& s : spots)
				if(s.id == spotId(0, LOCATION_HAND, 0))
					cur = &s;
		float best = 1e12f;
		if(!cur)
			for(const auto& s : spots) {
				const float dx = s.point.X - pad.cx, dy = s.point.Y - pad.cy;
				if(dx * dx + dy * dy < best) {
					best = dx * dx + dy * dy;
					cur = &s;
				}
			}
		pad_trail.clear();
	}
	const float ax = std::abs(pad.lx), ay = std::abs(pad.ly);
	const float tilt = std::max(ax, ay);
	if(tilt > (pad.dir ? 0.35f : 0.5f)) {
		int dir = ax > ay ? (pad.lx < 0 ? 1 : 2) : (pad.ly < 0 ? 3 : 4);
		if(pad.dir && dir != pad.dir && std::abs(ax - ay) < 0.2f)
			dir = pad.dir; // near a diagonal: keep going the same way
		// coming from the bottom screen or from the free cursor
		const bool from_below = std::exchange(pad.landing, false) || dual_nav;
		stickTakesOver(); // the left stick always means the field
		if(from_below) {
			// first light up where the cursor is, then move
			showCursor();
			pad.dir = dir;
			pad.repeat_ms = 320;
		} else {
			bool step = false;
			if(dir != pad.dir) {
				pad.dir = dir;
				pad.repeat_ms = 320;
				step = true;
			} else {
				pad.repeat_ms -= delta_ms;
				if(pad.repeat_ms <= 0) {
					pad.repeat_ms = 130.f / dual_cursor_speed;
					step = true;
				}
			}
			if(step) {
				if(const auto* next = nextSpot(spots, *cur, dir))
					cur = next;
				showCursor();
			}
		}
		pad.idle_ms = 0;
	} else {
		pad.dir = 0;
		if(!pad.hidden && !pad.lmb && !pad.rmb) {
			pad.idle_ms += delta_ms;
			if(dual_hide_ms > 0 && pad.idle_ms > static_cast<uint32_t>(dual_hide_ms))
				hideCursor(); // the frame stays, dimmed
		}
	}
	pad.spot = cur->id;
	pad_target = *cur;
	// follow the card if it moved (the hand closes up, a card is drawn)
	if(std::abs(pad.cx - cur->point.X) >= 1.f || std::abs(pad.cy - cur->point.Y) >= 1.f) {
		pad.cx = cur->point.X;
		pad.cy = cur->point.Y;
		if(!pad.hidden)
			postMouse(irr::EMIE_MOUSE_MOVED);
	}
}

// Fetch pictures before they're needed: everything visible in a duel, the deck and the
// first search results in the deck editor. The downloader skips what it already has.
void prefetchImages() {
	auto* g = ygo::mainGame;
	if(!g || !ygo::gImageDownloader)
		return;
	auto want = [](uint32_t code) {
		if(code && ygo::gImageDownloader->GetDownloadStatus(code, ygo::imgType::ART) == ygo::ImageDownloader::downloadStatus::NONE)
			ygo::gImageDownloader->AddToDownloadQueue(code, ygo::imgType::ART);
	};
	if(g->dInfo.isInDuel) {
		auto& f = g->dField;
		for(int p = 0; p < 2; p++)
			for(auto* pile : { &f.deck[p], &f.hand[p], &f.mzone[p], &f.szone[p], &f.grave[p], &f.remove[p], &f.extra[p] })
				for(auto* c : *pile)
					if(c)
						want(c->code);
	} else if(g->is_building) {
		const auto& deck = g->deckBuilder.GetCurrentDeck();
		for(auto* v : { &deck.main, &deck.extra, &deck.side })
			for(auto* c : *v)
				want(c->code);
		const auto& results = g->deckBuilder.results;
		// only the first screenful: image hosts don't like big bursts
		for(size_t i = 0; i < results.size() && i < 40; i++)
			want(results[i]->code);
	}
}

void updateCursor(uint32_t delta_ms) {
	pad.frame_ms = delta_ms;
	pad.since_stick = std::min(pad.since_stick + delta_ms, 10000u);
	if(pad.guard_ms > 0) {
		pad.guard_ms -= static_cast<int>(delta_ms);
		pad.lx = pad.ly = pad.rx = pad.ry = 0;
	}
	if(!dual_controller) {
		pad.jump = false;
		return;
	}
	const bool jump = jumpWanted();
	if(jump != pad.jump) {
		pad.jump = jump;
		pad.dir = 0;
		pad.grabbed = pad.moving = pad.floating = pad.landing = false;
		pad_target.id = -1;
	}
	if(!ygo::mainGame->dInfo.isInDuel)
		pad.spot = -1;
	const float dz = dual_deadzone;
	auto dead = [dz](float v) { return std::abs(v) < dz ? 0.f : v; };
	float mx = dead(pad.lx), my = dead(pad.ly);
	// Ease-in curve: small tilts for precision, full tilt to cross the screen quickly
	mx = mx * std::abs(mx);
	my = my * std::abs(my);
	if(!pad.jump && (mx != 0.f || my != 0.f))
		stickTakesOver(); // the left stick always means the field
	if(!dual_active) {
		if(pad.left || pad.hatx < -0.5f) mx = -0.6f;
		if(pad.right || pad.hatx > 0.5f) mx = 0.6f;
		if(pad.up || pad.haty < -0.5f) my = -0.6f;
		if(pad.down || pad.haty > 0.5f) my = 0.6f;
	}
	const auto& size = ygo::mainGame->window_size;
	// Right stick in a duel: the free cursor, unless the bottom screen has something to scroll
	const float fx = dead(pad.rx), fy = dead(pad.ry);
	const bool float_input = pad.jump && !dual_scrolling && (fx != 0.f || fy != 0.f);
	if(float_input) {
		pad.floating = true;
		stickTakesOver();
		showCursor();
		const float speed = size.Width * 1.1f / 1000.f * dual_cursor_speed;
		pad.cx = std::min(std::max(pad.cx + fx * std::abs(fx) * speed * delta_ms, 0.f), size.Width - 1.f);
		pad.cy = std::min(std::max(pad.cy + fy * std::abs(fy) * speed * delta_ms, 0.f), size.Height - 1.f);
		postMouse(irr::EMIE_MOUSE_MOVED);
	} else if(pad.floating && std::max(std::abs(pad.lx), std::abs(pad.ly)) > 0.5f) {
		pad.floating = false; // left stick: back to jumping, from the card nearest to the cursor
		pad.landing = true;
		pad.spot = -2;
		pad.dir = 0;
	}
	if(pad.jump && pad.floating) {
		markFloatingSpot();
		if(!float_input && !pad.hidden && !pad.lmb && !pad.rmb) {
			pad.idle_ms += delta_ms;
			if(dual_hide_ms > 0 && pad.idle_ms > static_cast<uint32_t>(dual_hide_ms))
				hideCursor();
		}
	} else if(pad.jump) {
		updateSelection(delta_ms);
	} else if(mx != 0.f || my != 0.f) {
		showCursor();
		const float tilt = std::min(1.f, std::sqrt(mx * mx + my * my));
		// over a card the cursor slows down (friction) unless the stick is pushed hard
		const float friction = pad.grabbed && tilt < 0.8f ? (dual_snap == 3 ? 0.3f : dual_snap == 1 ? 0.7f : 0.45f) : 1.f;
		const float speed = size.Width * 1.1f / 1000.f * friction * dual_cursor_speed; // full width in ~0.9s at 100%
		pad.cx = std::min(std::max(pad.cx + mx * speed * delta_ms, 0.f), size.Width - 1.f);
		pad.cy = std::min(std::max(pad.cy + my * speed * delta_ms, 0.f), size.Height - 1.f);
		if(ygo::mainGame->dInfo.isInDuel)
			magnetCursor(tilt, delta_ms);
		postMouse(irr::EMIE_MOUSE_MOVED);
		pad.moving = true;
	} else if(pad.moving) {
		pad.moving = false;
		snapCursorToCard();
	} else if(!pad.hidden && !pad.lmb && !pad.rmb) {
		// hide after a few quiet seconds
		pad.idle_ms += delta_ms;
		if(dual_hide_ms > 0 && pad.idle_ms > static_cast<uint32_t>(dual_hide_ms))
			hideCursor();
	}
	// Right stick scrolls lists and card text
	const float ry = dual_invert_scroll ? -dead(pad.ry) : dead(pad.ry);
	if(dual_active) {
		// right stick scrolls whatever the companion screen is showing
		if(ry != 0.f && !float_input) {
			pad.wheel_acc += ry * std::abs(ry) * delta_ms * 2.2f;
			const int px = static_cast<int>(pad.wheel_acc);
			if(px != 0) {
				pad.wheel_acc -= px;
				callDualString("dualScreenNav", epro::format(L"scroll {}", px));
			}
		} else {
			pad.wheel_acc = 0;
		}
		return;
	}
	if(ry != 0.f) {
		pad.wheel_acc += -ry * delta_ms / 90.f;
		while(std::abs(pad.wheel_acc) >= 1.f) {
			postMouse(irr::EMIE_MOUSE_WHEEL);
			pad.wheel_acc += pad.wheel_acc > 0 ? -1.f : 1.f;
		}
	} else {
		pad.wheel_acc = 0;
	}
}

/* ---- keeping moved buttons off the game screen ---- */

struct Parked {
	irr::gui::IGUIElement* element;
	irr::core::recti original;
};
std::vector<Parked> parked;

void park(irr::gui::IGUIElement* e) {
	const irr::core::recti away(-20000, -20000, -20000 + 10, -20000 + 10);
	const auto current = e->getRelativePosition();
	if(current == away)
		return;
	bool known = false;
	for(auto& p : parked) {
		if(p.element == e) {
			p.original = current; // the game moved it since (resize, phase layout)
			known = true;
		}
	}
	if(!known)
		parked.push_back({ e, current });
	e->setRelativePosition(away);
}

void updateParking() {
	auto* g = ygo::mainGame;
	std::vector<irr::gui::IGUIElement*> want;
	if(dual_active && g->dInfo.isInDuel) {
		if(!dual_panel) {
			want.push_back(g->wCardImg);
			want.push_back(g->wInfos);
		}
		if(fieldSelecting())
			want.push_back(g->stHintMsg); // it's the title of the choice on the companion screen
		for(irr::gui::IGUIElement* e : std::initializer_list<irr::gui::IGUIElement*>{
				g->wCmdMenu, g->btnRestartSingle,
				// prompts and card lists are fully handled on the companion screen
				g->wQuery, g->wOptions, g->wPosSelect, g->wFTSelect, g->wMessage, g->wCardSelect, g->wCardDisplay,
				g->wPhase, g->btnChainIgnore, g->btnChainAlways, g->btnChainWhenAvail, g->btnCancelOrFinish, g->btnLeaveGame,
				g->fpsCounter })
			want.push_back(e);
	} else if(dual_active && !g->is_building && g->wMainMenu->isVisible()) {
		// the main menu's buttons live on the companion screen's Home tab
		want.push_back(g->wMainMenu);
	}
	if(dual_active && !g->dInfo.isInDuel) {
		// questions and messages (the changelog one on the first start, deck editor warnings...)
		// are asked on the companion screen in every mode
		want.push_back(g->wQuery);
		want.push_back(g->wMessage);
	}
	bool phase_back = false;
	for(auto it = parked.begin(); it != parked.end();) {
		if(std::find(want.begin(), want.end(), it->element) == want.end()) {
			it->element->setRelativePosition(it->original);
			phase_back |= it->element == g->wPhase;
			it = parked.erase(it);
		} else {
			++it;
		}
	}
	if(phase_back)
		g->ResizePhaseButtons();
	for(auto* e : want)
		park(e);
}

void sendSnapshot() {
	auto* g = ygo::mainGame;
	const auto controls = collectControls();
	std::wstring out;
	const wchar_t* mode = g->dInfo.isInDuel ? L"duel" : (g->is_building ? (g->is_siding ? L"side" : L"deck") : L"menu");
	out += epro::format(L"mode\t{}\n", mode);
	out += epro::format(L"panel\t{}\n", dual_panel ? 1 : 0);
	if(!g->dInfo.isInDuel && !g->is_building)
		appendSettings(out);
	if(g->dInfo.isInDuel) {
		auto name = [](const std::vector<std::wstring>& names, int idx) -> std::wstring {
			return (idx >= 0 && idx < static_cast<int>(names.size())) ? cleanText(names[idx].data()) : L"";
		};
		out += epro::format(L"status\t{}\t{}\t{}\t{}\t{}\t{}\n", g->dInfo.lp[0], g->dInfo.lp[1], g->dInfo.turn,
							name(g->dInfo.selfnames, g->dInfo.current_player[0]),
							name(g->dInfo.opponames, g->dInfo.current_player[1]), g->dInfo.turn_player);
	}
	// Whatever question the game is asking right now
	auto prompt = [&](irr::gui::IGUIElement* window, irr::gui::IGUIElement* body) {
		if(!reallyVisible(window))
			return;
		std::wstring text = body ? cleanText(body->getText()) : L"";
		if(text.empty())
			text = cleanText(window->getText());
		if(text.empty())
			text = L"Choose an option";
		out += epro::format(L"prompt\t{}\n", text);
	};
	prompt(g->wQuery, g->stQMessage);
	prompt(g->wFileSave, g->stFileSaveHint); // "Save replay?" after a duel
	prompt(g->wOptions, g->stOptions);
	prompt(g->wMessage, g->stMessage);
	prompt(g->wFTSelect, nullptr);
	prompt(g->wPosSelect, nullptr);
	prompt(g->wHand, nullptr);
	prompt(g->wCardSelect, nullptr);
	prompt(g->wCardDisplay, nullptr);
	prompt(g->wANNumber, nullptr);
	prompt(g->wANCard, nullptr);
	if(g->is_building) {
		auto& db = g->deckBuilder;
		const int sel = g->cbDBDecks->getSelected();
		const auto& deck = db.GetCurrentDeck();
		const std::wstring name = sel >= 0 ? cleanText(g->cbDBDecks->getItem(sel)) : L"";
		const int lf = g->cbDBLFList->getSelected();
		const std::wstring lfname = lf >= 0 ? cleanText(g->cbDBLFList->getItem(lf)) : L"";
		out += epro::format(L"deckinfo\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\n",
							name, db.IsDirty() ? 1 : 0, deck.main.size(), db.main_monster_count, db.main_spell_count,
							db.main_trap_count, deck.extra.size(), db.extra_fusion_count, db.extra_synchro_count,
							db.extra_xyz_count, db.extra_link_count, deck.side.size(), lfname, cleanText(g->ebDeckname->getText()));
		// the deck itself and the first search results, as card codes for picture grids
		for(auto* c : deck.main)
			out += epro::format(L"deckcard\t0\t{}\n", c->code);
		for(auto* c : deck.extra)
			out += epro::format(L"deckcard\t1\t{}\n", c->code);
		for(auto* c : deck.side)
			out += epro::format(L"deckcard\t2\t{}\n", c->code);
		out += epro::format(L"resultcount\t{}\n", db.results.size());
		for(size_t i = 0; i < db.results.size() && i < 150; i++)
			out += epro::format(L"result\t{}\n", db.results[i]->code);
		auto items = [&](const wchar_t* kind, irr::gui::IGUIComboBox* cb) {
			const int selected = cb->getSelected();
			for(irr::u32 i = 0; i < cb->getItemCount(); i++)
				out += epro::format(L"{}\t{}\t{}\t{}\n", kind, i, static_cast<int>(i) == selected ? 1 : 0, cleanText(cb->getItem(i)));
		};
		if(!g->is_siding) {
			items(L"deckitem", g->cbDBDecks);
			items(L"lfitem", g->cbDBLFList);
			items(L"typeitem", g->cbCardType);
			// the finer filters the game offers for the chosen category
			if(g->cbCardType2->isEnabled())
				items(L"subitem", g->cbCardType2);
			if(g->cbRace->isEnabled())
				items(L"raceitem", g->cbRace);
			if(g->cbAttribute->isEnabled())
				items(L"attritem", g->cbAttribute);
			if(g->ebStar->isEnabled())
				out += epro::format(L"starval\t{}\n", cleanText(g->ebStar->getText()));
		}
		if(g->showingcard && !g->is_siding) {
			const auto st = db.CompanionState(g->showingcard);
			out += epro::format(L"cardstate\t{}\t{}\t{}\t{}\t{}\t{}\n", g->showingcard, st.in_main, st.in_extra,
								st.in_side, st.limit, st.can_add ? 1 : 0);
		}
	}
	const bool viewing = viewListOpen();
	bool picked_on_field = false;
	if(g->dInfo.isInDuel) {
		auto& f = g->dField;
		// Xyz materials of the monster under the cursor, for its description
		const ygo::ClientCard* hovered = nullptr;
		for(int p = 0; p < 2; p++)
			for(auto* zone : { &f.mzone[p], &f.szone[p] })
				for(auto* c : *zone)
					if(c && c == f.hovered_card)
						hovered = c;
		if(hovered && hovered->code && hovered->code == g->showingcard && (hovered->position & POS_FACEUP) &&
		   ((hovered->type & TYPE_XYZ) || !hovered->overlayed.empty())) {
			std::vector<std::pair<uint32_t, int>> names;
			for(const auto* m : hovered->overlayed) {
				auto it = std::find_if(names.begin(), names.end(), [&](const auto& n) { return n.first == m->code; });
				if(it == names.end())
					names.emplace_back(m->code, 1);
				else
					it->second++;
			}
			std::wstring text;
			for(const auto& n : names) {
				if(!text.empty())
					text += L", ";
				text += n.first ? cleanText(ygo::gDataManager->GetName(n.first).data()) : std::wstring(L"?");
				if(n.second > 1)
					text += epro::format(L" \u00D7{}", n.second);
			}
			out += epro::format(L"materials\t{}\t{}\t{}\n", hovered->code, hovered->overlayed.size(), text);
		}
		const auto back = navBackLabel();
		if(!back.empty())
			out += epro::format(L"back\t{}\n", back);
		const bool can_act = canActFromList();
		const bool chain = chainPicking();
		auto list = [&](const wchar_t* kind, irr::gui::IGUIElement* window, const std::vector<ygo::ClientCard*>& cards) {
			out += epro::format(L"cardlist\t{}\t{}\n", kind, cleanText(window->getText()));
			// ordering cards (deck top/bottom, chain order): the number given to each card so far
			const bool sorting = &cards == &f.selectable_cards && !f.sort_list.empty() && f.sort_list.size() >= cards.size();
			if(sorting)
				out += L"sorting\n";
			for(size_t i = 0; i < cards.size(); i++) {
				const auto* c = cards[i];
				const uint32_t ops = (chain || &cards == &f.display_cards) && can_act ? (c->cmdFlag & LIST_OPS) : 0;
				out += epro::format(L"card\t{}\t{}\t{}\t{}\t{}\t{}\t{}\n", i, c->code, c->is_selected ? 1 : 0, c->controler,
									static_cast<int>(c->location), sorting ? f.sort_list[i] : 0, ops);
			}
		};
		// the game's own words for what can be done with a card of the list
		auto opNames = [&]() {
			for(const auto& op : { std::make_pair(COMMAND_ACTIVATE, g->btnActivate), std::make_pair(COMMAND_SPSUMMON, g->btnSPSummon),
								  std::make_pair(COMMAND_RESET, g->btnReset) })
				out += epro::format(L"cardop\t{}\t{}\n", op.first, cleanText(op.second->getText()));
		};
		if(reallyVisible(g->wCardSelect))
			list(viewing ? L"view" : g->dInfo.curMsg == MSG_CONFIRM_CARDS ? L"display" : L"select", g->wCardSelect, f.selectable_cards);
		else if(reallyVisible(g->wCardDisplay)) {
			list(L"view", g->wCardDisplay, f.display_cards);
			opNames();
		}
		else if(fieldSelecting()) {
			// choices that live on the field: list them so they can be tapped down here
			const auto cards = fieldChoices();
			if(g->dInfo.curMsg == MSG_SELECT_PLACE || g->dInfo.curMsg == MSG_SELECT_DISFIELD)
				out += epro::format(L"zones\t{}\t{}\n", f.selectable_field, f.selected_field);
			if(cards.empty())
				out += epro::format(L"prompt\t{}\n", cleanText(g->stHintMsg->getText()));
			else
				list(L"field", g->stHintMsg, cards);
			if(chain) {
				opNames();
				// clicked on the field: that card is the one picked in the list
				if(g->wCmdMenu->isVisible())
					for(size_t i = 0; i < cards.size(); i++)
						if(cards[i] == f.clicked_card && (cards[i]->cmdFlag & LIST_OPS)) {
							out += epro::format(L"pick\t{}\n", i);
							picked_on_field = true;
						}
			}
			const bool can_cancel = g->dInfo.curMsg == MSG_SELECT_CHAIN ? !f.chain_forced : false;
			if(can_cancel && !reallyVisible(g->btnCancelOrFinish))
				out += L"fieldcancel\n";
		}
	}
	bool role_taken[DR_SHUFFLE + 1] = {};
	for(size_t i = 0; i < controls.size(); i++) {
		const auto& c = controls[i];
		if(!c.element)
			continue;
		// The rules allow one shuffle of the hand per phase and the game hides the button in between;
		// down here it keeps its place, switched off
		const bool resting = c.role == DR_SHUFFLE && !reallyVisible(c.element) && g->dInfo.isInDuel &&
			!g->dInfo.isReplay && g->dInfo.player_type != 7;
		if(!reallyVisible(c.element) && !resting)
			continue;
		if(viewing && c.group == DG_PROMPT)
			continue; // a list to look at has no answers; a question behind it waits until it's closed
		if(picked_on_field && c.group == DG_ACTION)
			continue; // offered with the picked card of the list
		int flags = 0;
		if(c.element->isEnabled() && !resting)
			flags |= DF_ENABLED;
		if(c.element->getType() == irr::gui::EGUIET_BUTTON) {
			auto* b = static_cast<irr::gui::IGUIButton*>(c.element);
			if(b->isPushButton())
				flags |= DF_TOGGLE;
			if(b->isPressed())
				flags |= DF_PRESSED;
		}
		if(c.group == DG_PHASE) {
			if(c.element->isSubElement())
				flags |= DF_CURRENT;
			if(c.element->getID() < 0)
				flags |= DF_INERT;
		}
		int role = roleApplies(c, controls) ? c.role : DR_NONE;
		// a controller button does one thing: only the first answer gets it (as clickRole does)
		if(c.group == DG_PROMPT && role != DR_NONE && c.element->isEnabled() && std::exchange(role_taken[role], true))
			role = DR_NONE;
		auto label = cleanText(c.label ? c.label : c.element->getText());
		if(label.empty())
			continue;
		out += epro::format(L"ctl\t{}\t{}\t{}\t{}\t{}\n", i, static_cast<int>(c.group), role, flags, label);
	}
	auto utf8 = BufferIO::EncodeUTF8(out);
	if(utf8 == dual_last_snapshot)
		return;
	dual_last_snapshot = utf8;
	JniAttacher jni;
	jmethodID mid = jni.env->GetMethodID(nativeActivity, "dualScreenControls", JPARAMS(JSTRING)JVOID);
	if(mid == 0) {
		jni.env->ExceptionClear();
		return;
	}
	jstring jtext = NewJavaString(jni.env, utf8);
	jni.env->CallVoidMethod(app_global->activity->clazz, mid, jtext);
	jni.env->DeleteLocalRef(jtext);
	if(!dualCheckJava(jni.env)) {
		dual_last_snapshot.clear(); // not delivered: send it again next time
		dual_java_error_age = 0;
	} else {
		dual_sent_ago = 0;
	}
}

}

void dualScreenFrame(uint32_t delta_ms) {
	if(!ygo::mainGame || !app_global)
		return;
	if(app_global->onInputEvent != gamepadInputHook) {
		irr_input_handler = app_global->onInputEvent;
		app_global->onInputEvent = gamepadInputHook;
	}
	tidyWindows();
	runPendingCardOp(delta_ms);
	updateAutoNav(delta_ms);
	updateCursor(delta_ms);
	updateParking();
	checkBackgroundsAfterSkinChange();
	dual_sent_ago += delta_ms;
	dual_java_error_age += delta_ms;
	if(dual_java_error_age > 20000)
		dual_java_error.clear();
	static uint32_t since_snapshot = 1000, since_prefetch = 0;
	since_snapshot += delta_ms;
	since_prefetch += delta_ms;
	// ~20 updates a second is plenty for the companion and keeps the game loop light
	if(dual_active && since_snapshot >= 50) {
		since_snapshot = 0;
		sendSnapshot();
	}
	if(dual_active && since_prefetch >= 1500) {
		since_prefetch = 0;
		prefetchImages();
	}
}

void dualScreenSetActive(bool active) {
	dual_active = active;
	dual_last_snapshot.clear(); // resend everything to a freshly created screen
}

void dualScreenSetKeyboard(bool open) {
	dual_keyboard = open;
}

void dualScreenSetScrolling(bool scrolling) {
	dual_scrolling = scrolling;
}

void dualScreenSetNintendoLayout(bool nintendo) {
	dual_nintendo = nintendo;
}

void dualScreenTogglePanel() {
	dual_panel = !dual_panel;
}

// The game screen's cursor is the selection frame: the game's own white hover square steps aside
bool dualScreenFieldCursor() {
	return dual_controller && pad.jump;
}

// The hand card under the selection frame stands out a little
float dualScreenCardScale(const ygo::ClientCard* card) {
	return card->is_hovered && card->location == LOCATION_HAND && dualScreenFieldCursor() ? 1.1f : 1.f;
}

// An action on a card of the open list (op: COMMAND_ACTIVATE, COMMAND_SPSUMMON or COMMAND_RESET)
void dualScreenCardOp(int index, int op) {
	auto* g = ygo::mainGame;
	if(!g || !g->dInfo.isInDuel || !canActFromList())
		return;
	std::vector<ygo::ClientCard*> cards;
	if(reallyVisible(g->wCardDisplay))
		cards = g->dField.display_cards;
	else if(chainPicking())
		cards = fieldChoices();
	if(index < 0 || index >= static_cast<int>(cards.size()))
		return;
	const auto bit = static_cast<uint32_t>(op);
	if((bit == COMMAND_ACTIVATE || bit == COMMAND_SPSUMMON || bit == COMMAND_RESET) && (cards[index]->cmdFlag & bit))
		queueCardOp(cards[index], bit);
}

void dualScreenCloseList() {
	if(viewListOpen())
		closeViewList();
}

bool dualScreenWideField() {
	return dual_active && !dual_panel;
}

void dualScreenQueue(std::function<void()> fn) {
	if(!app_global || !app_global->userData || !queued_messages_mutex || !events)
		return;
	std::lock_guard<epro::mutex> lock(*queued_messages_mutex);
	events->emplace_back(std::move(fn));
}

void dualScreenClickIndex(int index) {
	if(!ygo::mainGame)
		return;
	const auto controls = collectControls();
	if(index < 0 || index >= static_cast<int>(controls.size()))
		return;
	clickElement(controls[index].element);
}

// ---- Settings (the gear menu) mirrored on the bottom screen ----
std::vector<irr::gui::IGUIElement*> dual_settings;

void appendSettings(std::wstring& out) {
	auto* g = ygo::mainGame;
	dual_settings.clear();
	if(!g->gSettings.window)
		return;
	std::wstring group;
	std::wstring lastLabel;
	std::function<void(irr::gui::IGUIElement*)> walk = [&](irr::gui::IGUIElement* e) {
		const auto& children = e->getChildren();
		for(auto it = children.begin(); it != children.end(); ++it) {
			auto* c = *it;
			if(c->isSubElement())
				continue;
			const auto type = c->getType();
			if(type == irr::gui::EGUIET_TAB) { // every page of the window, shown or not
				group = cleanText(c->getText());
				lastLabel.clear();
				walk(c);
				continue;
			}
			if(!c->isVisible())
				continue;
			const int idx = static_cast<int>(dual_settings.size());
			switch(type) {
				case irr::gui::EGUIET_STATIC_TEXT:
					lastLabel = cleanText(c->getText());
					break;
				case irr::gui::EGUIET_CHECK_BOX:
					dual_settings.push_back(c);
					out += epro::format(L"setting\t{}\tcheck\t{}\t{}\t{}\n", idx, group, cleanText(c->getText()),
										static_cast<irr::gui::IGUICheckBox*>(c)->isChecked() ? 1 : 0);
					lastLabel.clear();
					break;
				case irr::gui::EGUIET_COMBO_BOX: {
					auto* cb = static_cast<irr::gui::IGUIComboBox*>(c);
					std::wstring items;
					for(irr::u32 i = 0; i < cb->getItemCount(); i++) {
						if(i)
							items += L'\x1f';
						items += cleanText(cb->getItem(i));
					}
					dual_settings.push_back(c);
					out += epro::format(L"setting\t{}\tcombo\t{}\t{}\t{}\t{}\n", idx, group,
										lastLabel.empty() ? L"Option" : lastLabel, cb->getSelected(), items);
					lastLabel.clear();
					break;
				}
				case irr::gui::EGUIET_SCROLL_BAR: {
					auto* sb = static_cast<irr::gui::IGUIScrollBar*>(c);
					dual_settings.push_back(c);
					out += epro::format(L"setting\t{}\tslider\t{}\t{}\t{}\t{},{}\n", idx, group,
										lastLabel.empty() ? L"Level" : lastLabel, sb->getPos(), sb->getMin(), sb->getMax());
					lastLabel.clear();
					break;
				}
				case irr::gui::EGUIET_BUTTON: {
					const auto text = cleanText(c->getText());
					if(!text.empty()) {
						dual_settings.push_back(c);
						out += epro::format(L"setting\t{}\tbutton\t{}\t{}\t0\n", idx, group, text);
					}
					break;
				}
				default:
					walk(c); // panels and other containers
					break;
			}
		}
	};
	walk(g->gSettings.window);
}

// Zone choice from the bottom screen: click the middle of that zone on the game screen,
// so the game's own selection code (including the Extra Monster Zone rules) does the rest.
void dualScreenPickZone(int bit) {
	auto* g = ygo::mainGame;
	if(!g || !g->dInfo.isInDuel || bit < 0 || bit > 31 || !fieldSelecting())
		return;
	const int player = bit >= 16 ? 1 : 0;
	const int b = bit % 16;
	const bool mzone = b < 8;
	int seq = mzone ? b : b - 8;
	int side = player;
	if(mzone && seq >= 5 && player == 1) { // the opponent's Extra Monster Zones are the shared ones
		side = 0;
		seq = 11 - seq;
	}
	if(mzone && seq > 6)
		return;
	const irr::video::S3DVertex* quad = mzone ? ygo::matManager.vFieldMzone[side][seq] : ygo::matManager.getSzone()[side][seq];
	irr::core::vector3df mid{ 0, 0, 0 };
	for(int i = 0; i < 4; i++)
		mid += quad[i].Pos;
	mid /= 4.0f;
	const auto p = g->smgr->getSceneCollisionManager()->getScreenCoordinatesFrom3DPosition(mid, g->camera);
	if(p.X >= 0 && p.Y >= 0)
		clickScreen(p);
}

void dualScreenSetting(int index, int value) {
	auto* g = ygo::mainGame;
	if(!g || index < 0 || index >= static_cast<int>(dual_settings.size()))
		return;
	auto* e = dual_settings[index];
	irr::SEvent ev{};
	ev.EventType = irr::EET_GUI_EVENT;
	ev.GUIEvent.Caller = e;
	ev.GUIEvent.Element = nullptr;
	switch(e->getType()) {
		case irr::gui::EGUIET_CHECK_BOX:
			static_cast<irr::gui::IGUICheckBox*>(e)->setChecked(value != 0);
			ev.GUIEvent.EventType = irr::gui::EGET_CHECKBOX_CHANGED;
			break;
		case irr::gui::EGUIET_COMBO_BOX: {
			auto* cb = static_cast<irr::gui::IGUIComboBox*>(e);
			if(value < 0 || value >= static_cast<int>(cb->getItemCount()))
				return;
			cb->setSelected(value);
			ev.GUIEvent.EventType = irr::gui::EGET_COMBO_BOX_CHANGED;
			break;
		}
		case irr::gui::EGUIET_SCROLL_BAR:
			static_cast<irr::gui::IGUIScrollBar*>(e)->setPos(value);
			ev.GUIEvent.EventType = irr::gui::EGET_SCROLL_BAR_CHANGED;
			break;
		case irr::gui::EGUIET_BUTTON:
			ev.GUIEvent.EventType = irr::gui::EGET_BUTTON_CLICKED;
			break;
		default:
			return;
	}
	if(e->getParent())
		e->getParent()->OnEvent(ev);
	dual_last_snapshot.clear(); // show the new values right away
}

void dualScreenSelectCombo(int which, int index) {
	auto* g = ygo::mainGame;
	if(!g || !g->is_building || g->is_siding)
		return;
	if(which == 6) { // level / rank: 0 clears it
		g->ebStar->setText(index > 0 ? epro::to_wstring(index).data() : L"");
		g->deckBuilder.StartFilter();
		return;
	}
	irr::gui::IGUIComboBox* cb = which == 0 ? g->cbDBDecks : which == 1 ? g->cbDBLFList : which == 2 ? g->cbCardType
		: which == 3 ? g->cbCardType2 : which == 4 ? g->cbRace : g->cbAttribute;
	if(index < 0 || index >= static_cast<int>(cb->getItemCount()))
		return;
	cb->setSelected(index);
	irr::SEvent ev{};
	ev.EventType = irr::EET_GUI_EVENT;
	ev.GUIEvent.Caller = cb;
	ev.GUIEvent.Element = nullptr;
	ev.GUIEvent.EventType = irr::gui::EGET_COMBO_BOX_CHANGED;
	cb->getParent()->OnEvent(ev);
	if(which >= 2)
		g->deckBuilder.StartFilter();
}

void dualScreenDeckCard(int op, int code) {
	auto* g = ygo::mainGame;
	if(!g || !g->is_building)
		return;
	const uint32_t target = code ? static_cast<uint32_t>(code) : g->showingcard;
	if(!target)
		return;
	switch(op) {
		case 0: g->deckBuilder.CompanionAdd(target, false); break;
		case 1: g->deckBuilder.CompanionAdd(target, true); break;
		case 2: g->deckBuilder.CompanionRemove(target); break;
		case 3: g->ShowCardInfo(target); break; // just look at it
		default: break;
	}
}

void dualScreenEditDeckName() {
	auto* g = ygo::mainGame;
	if(!g || !g->is_building || g->is_siding)
		return;
	// Same as tapping the name box on the game screen; Save as / Rename then use it
	g->env->setFocus(g->ebDeckname);
	showInputDialog(BufferIO::EncodeUTF8(g->ebDeckname->getText()));
}

void dualScreenPile(int which) {
	auto* g = ygo::mainGame;
	if(!g || !g->dInfo.isInDuel || which < 0 || which > 7)
		return;
	static constexpr int location[] = { LOCATION_GRAVE, LOCATION_REMOVED, LOCATION_EXTRA };
	if(which % 4 < 3) {
		auto& f = g->dField;
		const int player = which / 4;
		const auto& pile = which % 4 == 0 ? f.grave[player] : which % 4 == 1 ? f.remove[player] : f.extra[player];
		if(!pile.empty())
			openPileView(location[which % 4], player);
		return;
	}
	// Same as the F1-F8 hotkeys: own GY, banished, Extra, materials, then the opponent's
	irr::SEvent ev{};
	ev.EventType = irr::EET_KEY_INPUT_EVENT;
	ev.KeyInput.Key = static_cast<irr::EKEY_CODE>(irr::KEY_F1 + which);
	ev.KeyInput.PressedDown = false;
	g->device->postEventFromUser(ev);
}

void dualScreenPickCard(int index, bool info_only) {
	auto* g = ygo::mainGame;
	if(!g || !g->dInfo.isInDuel)
		return;
	auto& f = g->dField;
	const bool select = reallyVisible(g->wCardSelect);
	const bool display = !select && reallyVisible(g->wCardDisplay);
	if(!select && !display) {
		if(!fieldSelecting())
			return;
		if(index == -2) { // back from a picked card to the list
			g->wCmdMenu->setVisible(false);
			return;
		}
		if(index < 0) { // "Don't activate" / cancel, same as a right click
			f.CancelOrFinish();
			return;
		}
		const auto cards = fieldChoices();
		if(index >= static_cast<int>(cards.size()))
			return;
		if(info_only) {
			if(cards[index]->code)
				g->ShowCardInfo(cards[index]->code);
			return;
		}
		auto* card = cards[index];
		// in a pile: this is the card the player picked, no need to look for it in there again
		if((card->location & PILES) && canActFromList()) {
			const uint32_t op = card->cmdFlag & COMMAND_ACTIVATE ? COMMAND_ACTIVATE : card->cmdFlag & COMMAND_RESET;
			if(op) {
				queueCardOp(card, op);
				return;
			}
		}
		irr::core::position2di p;
		if(cardScreenPos(card, p))
			clickScreen(p);
		return;
	}
	const auto& cards = select ? f.selectable_cards : f.display_cards;
	if(index < 0 || index >= static_cast<int>(cards.size()))
		return;
	if(info_only || display) {
		if(cards[index]->code)
			g->ShowCardInfo(cards[index]->code);
		return;
	}
	// The window shows 5 cards at a time; scroll so the card is in view, then press its slot
	auto* bar = g->scrCardList;
	int pos = std::min(index * 10, bar->getMax());
	pos -= pos % 10;
	bar->setPos(pos);
	const int slot = index - pos / 10;
	if(slot < 0 || slot > 4)
		return;
	clickElement(g->btnCardSelect[slot]);
}

void dualScreenOpenPile(int location) {
	auto* g = ygo::mainGame;
	if(!g || !g->dInfo.isInDuel)
		return;
	auto& f = g->dField;
	const std::vector<ygo::ClientCard*>* pile = nullptr;
	switch(location) {
		case LOCATION_DECK: pile = &f.deck[0]; break;
		case LOCATION_GRAVE: pile = &f.grave[0]; break;
		case LOCATION_REMOVED: pile = &f.remove[0]; break;
		case LOCATION_EXTRA: pile = &f.extra[0]; break;
		default: return;
	}
	if(pile->empty())
		return;
	if(location != LOCATION_DECK || g->dInfo.isSingleMode) {
		// the cards themselves; the ones that can do something right now offer it in the list
		openPileView(location, 0);
		return;
	}
	// The deck of a real duel stays closed; only its actions, if it has any
	if(!canActFromList())
		return;
	int command_flag = 0;
	for(auto* pcard : *pile)
		command_flag |= pcard->cmdFlag;
	if(!command_flag)
		return;
	f.command_controler = 0;
	f.command_location = location;
	f.command_sequence = 0;
	f.list_command = 1;
	f.ShowMenu(command_flag, 0, 0);
}

void dualScreenRequestImage(int code) {
	const auto image = loadCardImageBytes(static_cast<uint32_t>(code));
	// Not on disk yet (e.g. search results never shown on the game screen): fetch it;
	// the companion asks again shortly.
	if(image.empty() && ygo::gImageDownloader &&
	   ygo::gImageDownloader->GetDownloadStatus(static_cast<uint32_t>(code), ygo::imgType::ART) == ygo::ImageDownloader::downloadStatus::NONE)
		ygo::gImageDownloader->AddToDownloadQueue(static_cast<uint32_t>(code), ygo::imgType::ART);
	JniAttacher jni;
	jmethodID mid = jni.env->GetMethodID(nativeActivity, "dualScreenCardImage", JPARAMS(JINT JARRAY(JBYTE))JVOID);
	if(mid == 0) {
		jni.env->ExceptionClear();
		return;
	}
	jbyteArray jimage = nullptr;
	if(!image.empty()) {
		jimage = jni.env->NewByteArray(static_cast<jsize>(image.size()));
		jni.env->SetByteArrayRegion(jimage, 0, static_cast<jsize>(image.size()), reinterpret_cast<const jbyte*>(image.data()));
	}
	jni.env->CallVoidMethod(app_global->activity->clazz, mid, static_cast<jint>(code), jimage);
	dualCheckJava(jni.env);
	if(jimage)
		jni.env->DeleteLocalRef(jimage);
}

namespace {
// [0] = duel/deck/top-down backgrounds, [1] = main menu background
irr::video::ITexture* dual_bg[2] = {};
irr::video::ITexture* dual_bg_orig[4] = {};
}

// A skin change reloads the game's pictures and frees ours along the way. Notice it, forget the
// freed textures (without freeing them again) and ask the companion to paint them once more.
irr::video::SColor dual_accent(255, 200, 160, 255); // cursor colour: the companion theme's accent

void dualScreenSetBindings(const std::vector<int>& codes) {
	for(int a = 0; a < PA_COUNT; a++)
		dual_binds[a] = a < static_cast<int>(codes.size()) ? codes[a] : 0;
	dual_binds_set = true;
}

void dualScreenCaptureButton(bool on) {
	dual_capture = on;
}

void dualScreenSetPadOptions(int speed_pct, int snap, int hide_ms, int deadzone_pct, bool invert_scroll) {
	dual_cursor_speed = std::min(std::max(speed_pct, 25), 300) / 100.f;
	dual_snap = std::min(std::max(snap, 0), 3);
	dual_hide_ms = std::max(hide_ms, 0);
	dual_deadzone = std::min(std::max(deadzone_pct, 2), 60) / 100.f;
	dual_invert_scroll = invert_scroll;
}

void dualScreenSetAccent(uint32_t argb) {
	dual_accent = irr::video::SColor(255, (argb >> 16) & 0xFF, (argb >> 8) & 0xFF, argb & 0xFF);
}

void checkBackgroundsAfterSkinChange() {
	auto* g = ygo::mainGame;
	if(!g || (!dual_bg[0] && !dual_bg[1]))
		return;
	auto& im = g->imageManager;
	irr::video::ITexture* slots[4] = { im.tBackGround, im.tBackGround_menu, im.tBackGround_deck, im.tBackGround_duel_topdown };
	bool lost = false;
	for(auto*& ours : dual_bg) {
		if(!ours)
			continue;
		if(std::find(std::begin(slots), std::end(slots), ours) == std::end(slots)) {
			ours = nullptr; // removed by the skin reload
			lost = true;
		}
	}
	if(!lost)
		return;
	for(int i = 0; i < 4; i++)
		dual_bg_orig[i] = slots[i];
	callDualVoid("dualScreenRefreshBackground");
}

// ---- Night sky: twinkling stars and the odd shooting star (main menu), plus a faint galaxy (duels) ----
namespace {
uint32_t star_seed = 0x2545F491u;
float rnd() { // tiny xorshift: no need for <random> here
	star_seed ^= star_seed << 13; star_seed ^= star_seed >> 17; star_seed ^= star_seed << 5;
	return (star_seed & 0xFFFFFF) / static_cast<float>(0x1000000);
}
struct Sky {
	struct Star { float x, y, size, phase, speed; };
	struct Meteor { float x, y, dx, dy, life, length; };
	int count; float brightness, meteor_min, meteor_span; bool spare_title;
	std::vector<Star> stars;
	Meteor meteor{ 0, 0, 0, 0, -1, 0 };
	float next_meteor = 3.0f, clock = 0.0f;

	void draw(irr::video::IVideoDriver* driver, uint32_t delta_ms) {
		const auto size = driver->getScreenSize();
		const float w = static_cast<float>(size.Width), h = static_cast<float>(size.Height);
		const float dt = std::min(delta_ms, 100u) / 1000.0f;
		clock += dt;
		if(stars.empty()) {
			for(int i = 0; i < count; i++) {
				Star s{ rnd(), rnd(), 1.0f + rnd() * rnd() * 2.2f, rnd() * 6.283f, 0.6f + rnd() * 1.6f };
				// keep the title readable: fewer stars over the middle
				if(spare_title && s.x > 0.25f && s.x < 0.75f && s.y > 0.25f && s.y < 0.62f && rnd() < 0.8f)
					continue;
				stars.push_back(s);
			}
		}
		const float scale = h / 720.0f;
		for(auto& s : stars) {
			s.y += dt * 0.004f * s.speed; // a very slow drift downwards
			if(s.y > 1.0f)
				s.y -= 1.0f;
			const float twinkle = 0.55f + 0.45f * std::sin(clock * s.speed * 1.7f + s.phase);
			const auto a = static_cast<irr::u32>((40 + 150 * twinkle * std::min(1.0f, s.size / 2.0f)) * brightness);
			const int px = static_cast<int>(s.x * w), py = static_cast<int>(s.y * h);
			const int r = std::max(1, static_cast<int>(s.size * scale));
			driver->draw2DRectangle(irr::video::SColor(a, 225, 232, 255), irr::core::recti(px, py, px + r, py + r));
		}
		next_meteor -= dt;
		if(meteor.life < 0 && next_meteor <= 0) {
			meteor = { 0.15f + rnd() * 0.7f, rnd() * 0.35f, 0.0f, 0.0f, 1.0f, 0.10f + rnd() * 0.08f };
			const float angle = 0.35f + rnd() * 0.5f; // heading down, left or right
			const float dir = rnd() < 0.5f ? -1.0f : 1.0f;
			meteor.dx = std::cos(angle) * dir;
			meteor.dy = std::sin(angle);
			next_meteor = meteor_min + rnd() * meteor_span;
		}
		if(meteor.life >= 0) {
			const float speed = 0.55f; // screen heights per second
			meteor.x += meteor.dx * speed * dt * (h / w);
			meteor.y += meteor.dy * speed * dt;
			meteor.life -= dt * 1.3f;
			const float fade = std::min(1.0f, meteor.life * 2.5f) * brightness;
			const irr::core::vector2df head(meteor.x * w, meteor.y * h);
			const irr::core::vector2df tail_dir(-meteor.dx, -meteor.dy);
			const int pieces = 14;
			for(int i = 0; i < pieces; i++) {
				const float t0 = static_cast<float>(i) / pieces, t1 = static_cast<float>(i + 1) / pieces;
				const auto p0 = head + tail_dir * (meteor.length * h * t0);
				const auto p1 = head + tail_dir * (meteor.length * h * t1);
				const auto alpha = static_cast<irr::u32>(std::max(0.0f, 230.0f * (1.0f - t0) * fade));
				const irr::video::SColor c(alpha, 255, 244, 214);
				const irr::core::position2di a0(static_cast<int>(p0.X), static_cast<int>(p0.Y));
				const irr::core::position2di a1(static_cast<int>(p1.X), static_cast<int>(p1.Y));
				driver->draw2DLine(a0, a1, c);
				if(i < 4) // a slightly thicker, brighter head
					driver->draw2DLine({ a0.X, a0.Y + 1 }, { a1.X, a1.Y + 1 }, c);
			}
			if(meteor.life < 0 || meteor.x < -0.2f || meteor.x > 1.2f || meteor.y > 1.1f)
				meteor.life = -1;
		}
	}
};
Sky menu_sky{ 140, 1.0f, 5.0f, 7.0f, true };
Sky duel_sky{ 90, 0.55f, 9.0f, 10.0f, false }; // dimmer and rarer: it must not distract from the duel
irr::video::ITexture* galaxy = nullptr;

// A faint band of colour across the sky, made once: soft indigo, violet and teal clouds
irr::video::ITexture* makeGalaxy(irr::video::IVideoDriver* driver) {
	const irr::u32 W = 256, H = 144;
	auto* img = driver->createImage(irr::video::ECF_A8R8G8B8, { W, H });
	if(!img)
		return nullptr;
	struct Cloud { float x, y, r, cr, cg, cb, a; };
	std::vector<Cloud> clouds;
	for(int i = 0; i < 26; i++) {
		const float t = rnd();
		// along a diagonal band from lower left to upper right
		const float x = 0.05f + t * 0.9f, y = 0.78f - t * 0.56f + (rnd() - 0.5f) * 0.22f;
		const int pal = static_cast<int>(rnd() * 3);
		const float cr[] = { 70, 120, 40 }, cg[] = { 80, 60, 140 }, cb[] = { 200, 190, 170 };
		clouds.push_back({ x, y, 0.06f + rnd() * 0.14f, cr[pal], cg[pal], cb[pal], 0.35f + rnd() * 0.4f });
	}
	for(irr::u32 py = 0; py < H; py++)
		for(irr::u32 px = 0; px < W; px++) {
			const float x = px / static_cast<float>(W), y = py / static_cast<float>(H);
			float r = 0, gg = 0, b = 0, a = 0;
			for(const auto& c : clouds) {
				const float dx = (x - c.x) * (W / static_cast<float>(H)), dy = y - c.y;
				const float k = std::exp(-(dx * dx + dy * dy) / (c.r * c.r)) * c.a;
				r += c.cr * k; gg += c.cg * k; b += c.cb * k; a += k;
			}
			const float alpha = std::min(1.0f, a) * 70.0f; // faint on purpose
			const float n = a > 0 ? 1.0f / a : 0;
			img->setPixel(px, py, irr::video::SColor(static_cast<irr::u32>(alpha), static_cast<irr::u32>(std::min(255.f, r * n)),
													 static_cast<irr::u32>(std::min(255.f, gg * n)), static_cast<irr::u32>(std::min(255.f, b * n))));
		}
	auto* tex = driver->addTexture("dual_galaxy", img);
	img->drop();
	return tex;
}
}

void dualScreenDrawStarfield(uint32_t delta_ms) {
	auto* g = ygo::mainGame;
	if(!g || !g->driver || g->dInfo.isInLobby)
		return;
	menu_sky.draw(g->driver, delta_ms);
}

// Duels: only over our own dark background, never over a skin's picture
void dualScreenDrawGalaxy(uint32_t delta_ms) {
	auto* g = ygo::mainGame;
	if(!g || !g->driver || !dual_bg[0] || g->imageManager.tBackGround != dual_bg[0])
		return;
	if(!galaxy)
		galaxy = makeGalaxy(g->driver);
	const auto size = g->driver->getScreenSize();
	if(galaxy) {
		static float t = 0;
		t += std::min(delta_ms, 100u) / 1000.0f;
		const auto breathe = static_cast<irr::u32>(200 + 55 * std::sin(t * 0.25f)); // a slow, barely-there glow
		const irr::video::SColor c(breathe, 255, 255, 255);
		const irr::video::SColor colors[4] = { c, c, c, c };
		const auto ts = galaxy->getOriginalSize();
		g->driver->draw2DImage(galaxy, irr::core::recti(0, 0, size.Width, size.Height),
							   irr::core::recti(0, 0, ts.Width, ts.Height), nullptr, colors, true);
	}
	duel_sky.draw(g->driver, delta_ms);
}

void dualScreenSetBackground(std::vector<uint32_t> pixels, int width, int height, bool menu) {
	auto* g = ygo::mainGame;
	if(!g || !g->driver)
		return;
	auto& im = g->imageManager;
	irr::video::ITexture** slots[4] = { &im.tBackGround, &im.tBackGround_menu, &im.tBackGround_deck, &im.tBackGround_duel_topdown };
	const int which = menu ? 1 : 0;
	auto ours = [&](irr::video::ITexture* t) { return t && (t == dual_bg[0] || t == dual_bg[1]); };
	// the skin may have been reloaded since we last looked: remember its new pictures
	for(int i = 0; i < 4; i++)
		if(*slots[i] && !ours(*slots[i]))
			dual_bg_orig[i] = *slots[i];
	if(dual_bg[which]) {
		auto* old = dual_bg[which];
		dual_bg[which] = nullptr;
		for(int i = 0; i < 4; i++) {
			if(*slots[i] != old)
				continue;
			// the menu falls back to the plain theme picture, everything else to the skin's
			*slots[i] = (i == 1 && dual_bg[0]) ? dual_bg[0] : dual_bg_orig[i];
		}
		g->driver->removeTexture(old);
	}
	if(pixels.empty() || width <= 0 || height <= 0)
		return;
	auto* image = g->driver->createImageFromData(irr::video::ECF_A8R8G8B8,
												 irr::core::dimension2d<irr::u32>(width, height), pixels.data(), false, false);
	if(!image)
		return;
	dual_bg[which] = g->driver->addTexture(menu ? "dual_screen_background_menu" : "dual_screen_background", image);
	image->drop();
	if(!dual_bg[which])
		return;
	if(menu) {
		*slots[1] = dual_bg[1];
	} else {
		*slots[0] = *slots[2] = dual_bg[0];
		if(dual_bg_orig[3])
			*slots[3] = dual_bg[0];
		if(!dual_bg[1])
			*slots[1] = dual_bg[0]; // until a menu picture arrives
	}
}

void dualScreenChat() {
	auto* g = ygo::mainGame;
	if(!g || !(g->dInfo.isInDuel || g->dInfo.isInLobby) || g->dInfo.isReplay)
		return;
	// Same as typing in the game's chat box: Java asks for the text, enter sends it
	g->env->setFocus(g->ebChatInput);
	showInputDialog("");
}

void dualScreenOpenSearch() {
	auto* g = ygo::mainGame;
	if(!g || !g->is_building || !reallyVisible(g->ebCardName))
		return;
	// Same flow as tapping the search box: focus it, ask Java for the text, Java answers
	// through putMessageBoxResult which fills the box and presses enter (= search).
	g->env->setFocus(g->ebCardName);
	showInputDialog(BufferIO::EncodeUTF8(g->ebCardName->getText()));
}

// Small readout on the game screen while the game waits for a choice: drawn by the game itself,
// so it still tells the story when the bottom screen shows nothing.
void drawDiagnostics() {
	auto* g = ygo::mainGame;
	if(!dual_active || !g->dInfo.isInDuel)
		return;
	const auto msg = g->dInfo.curMsg;
	const bool waiting = msg >= MSG_SELECT_BATTLECMD && msg <= MSG_SORT_CHAIN && msg != MSG_SELECT_IDLECMD &&
		msg != MSG_SELECT_BATTLECMD;
	(void)waiting;
	if(dual_java_error.empty()) // only shown if something went wrong
		return;
	std::wstring text;
	if(false) {
		auto st = [](irr::gui::IGUIElement* e) { return !e->isVisible() ? L"off" : e->isTrulyVisible() ? L"on" : L"hidden"; };
		text = epro::format(L"waiting {} | select {} display {} query {} options {} | cards {} | sent {} ms ago | fade {}",
							static_cast<int>(msg), st(g->wCardSelect), st(g->wCardDisplay), st(g->wQuery), st(g->wOptions),
							g->dField.selectable_cards.size(), dual_sent_ago, g->fadingList.size());
	}
	if(!dual_java_error.empty())
		text += L"  ERR " + BufferIO::DecodeUTF8(dual_java_error);
	auto* font = g->env->getSkin()->getFont();
	if(!font)
		return;
	const irr::core::recti box(4, 4, g->window_size.Width - 4, 4 + g->window_size.Height / 22);
	g->driver->draw2DRectangle(irr::video::SColor(170, 0, 0, 0), box);
	font->draw(text.data(), box, irr::video::SColor(255, 255, 230, 120), false, true);
}

namespace {
// The outline of a quad, moved outwards by some pixels
void drawOutline(const Quad& q, float grow, irr::video::SColor color) {
	std::array<irr::core::position2di, 4> p;
	for(int i = 0; i < 4; i++) {
		auto a = q[i] - q[(i + 3) % 4], b = q[i] - q[(i + 1) % 4];
		a.normalize();
		b.normalize();
		const auto at = q[i] + (a + b) * grow;
		p[i].set(static_cast<irr::s32>(std::lround(at.X)), static_cast<irr::s32>(std::lround(at.Y)));
	}
	for(int i = 0; i < 4; i++)
		ygo::mainGame->driver->draw2DLine(p[i], p[(i + 1) % 4], color);
}

// Selection mode: a thick glowing frame that hugs the card and glides to the next one.
// Dimmed while the controller is on the bottom screen or nothing has moved for a while.
void drawSelection() {
	static Quad frame{}, echo[2]{};
	static bool placed = false;
	static float clock = 0, level = 1;
	if(pad_target.id < 0 || pad.away) {
		placed = false;
		return;
	}
	const float dt = static_cast<float>(std::min(pad.frame_ms, 100u));
	clock += dt / 1000.f;
	auto approach = [dt](Quad& q, const Quad& to, float ms) {
		const float k = 1.f - std::exp(-dt / ms);
		for(int i = 0; i < 4; i++)
			q[i] += (to[i] - q[i]) * k;
	};
	if(!placed) {
		frame = echo[0] = echo[1] = pad_target.quad;
		placed = true;
	}
	approach(frame, pad_target.quad, 28.f); // there in about a tenth of a second
	approach(echo[0], pad_target.quad, 50.f);
	approach(echo[1], pad_target.quad, 75.f);
	level += ((pad.hidden ? 0.4f : 1.f) - level) * (1.f - std::exp(-dt / 60.f));

	const float unit = std::max(0.6f, ygo::mainGame->window_size.Height / 1080.f);
	const float pulse = 0.5f + 0.5f * std::sin(clock * 5.2f);
	auto color = [&](float alpha, float white) {
		auto mix = [white](irr::u32 c) { return static_cast<irr::u32>(c + (255 - c) * white); };
		return irr::video::SColor(static_cast<irr::u32>(std::min(255.f, alpha * level)), mix(dual_accent.getRed()),
								  mix(dual_accent.getGreen()), mix(dual_accent.getBlue()));
	};
	// on the move it leaves a short trail
	for(int i = 1; i >= 0; i--)
		if((echo[i][0] - frame[0]).getLength() + (echo[i][2] - frame[2]).getLength() > 8.f * unit)
			for(int j = 0; j < 3; j++)
				drawOutline(echo[i], j * 1.f, color(i ? 60.f : 110.f, 0));
	const float thick = (pad_target.empty ? 2.5f : 6.f) * unit;
	const float glow = (pad_target.empty ? 4.f : 12.f) * unit;
	const irr::video::SColor dark(static_cast<irr::u32>(200 * level), 6, 8, 14);
	drawOutline(frame, 0.f, dark);
	for(float j = 1.f; j <= thick; j += 0.7f) // brightest along the middle
		drawOutline(frame, j, color(255, (0.25f + 0.35f * pulse) * (1.f - std::abs(2.f * j / thick - 1.f))));
	for(float j = 1.f; j <= glow; j += 1.f) {
		const float fade = 1.f - j / glow;
		drawOutline(frame, thick + j, color(150.f * fade * fade * (0.45f + 0.55f * pulse), 0));
	}
}
}

void dualScreenDrawOverlay() {
	if(ygo::mainGame)
		drawDiagnostics();
	if(ygo::mainGame && dualScreenFieldCursor()) {
		drawSelection();
		if(!pad.floating)
			return;
	}
	if(!dual_controller || !ygo::mainGame || pad.cx < 0 || pad.hidden)
		return;
	auto* driver = ygo::mainGame->driver;
	const irr::core::position2di c(static_cast<irr::s32>(pad.cx), static_cast<irr::s32>(pad.cy));
	const irr::s32 r = std::max<irr::s32>(8, static_cast<irr::s32>(ygo::mainGame->window_size.Height / 70));
	if(pad.grabbed && !pad.floating && ygo::mainGame->dInfo.isInDuel) {
		// grabbed a card: four gold corner brackets close in around the cursor
		pad.grab_anim = std::min(1.f, pad.grab_anim + 0.12f);
		const float e = 1.f - (1.f - pad.grab_anim) * (1.f - pad.grab_anim);
		const irr::s32 R = static_cast<irr::s32>(r * (3.2f - 1.2f * e));
		const irr::s32 L = std::max<irr::s32>(4, R / 2);
		const irr::video::SColor gold(static_cast<irr::u32>(120 + 135 * e), dual_accent.getRed(), dual_accent.getGreen(), dual_accent.getBlue());
		for(int sx : { -1, 1 })
			for(int sy : { -1, 1 }) {
				const irr::core::position2di corner(c.X + sx * R, c.Y + sy * R);
				for(int t = 0; t < 2; t++) { // two pixels thick
					driver->draw2DLine({ corner.X, corner.Y + t * sy * -1 }, { corner.X - sx * L, corner.Y + t * sy * -1 }, gold);
					driver->draw2DLine({ corner.X + t * sx * -1, corner.Y }, { corner.X + t * sx * -1, corner.Y - sy * L }, gold);
				}
			}
	}
	// the theme's accent colour (sent by the companion), with a dark outline for contrast
	const irr::video::SColor outline(220, 10, 10, 16), ring(255, dual_accent.getRed(), dual_accent.getGreen(), dual_accent.getBlue()),
		dot(255, 255, 255, 255);
	driver->draw2DPolygon(c, static_cast<irr::f32>(r + 2), outline, 24);
	driver->draw2DPolygon(c, static_cast<irr::f32>(r + 1), ring, 24);
	driver->draw2DPolygon(c, static_cast<irr::f32>(r), ring, 24);
	driver->draw2DPolygon(c, static_cast<irr::f32>(r - 1), outline, 24);
	driver->draw2DRectangle(outline, { c.X - 3, c.Y - 3, c.X + 4, c.Y + 4 });
	driver->draw2DRectangle(dot, { c.X - 2, c.Y - 2, c.X + 3, c.Y + 3 });
}

void dispatchQueuedMessages() {
	auto& _events = *events;
	std::unique_lock<epro::mutex> lock(*queued_messages_mutex);
	while(!_events.empty()) {
		const auto event = _events.front();
		_events.pop_front();
		lock.unlock();
		event();
		lock.lock();
	}
}

}

extern "C" int edopro_main(int argc, char* argv[]);

void android_main(android_app* app) {
	int retval = 0;
	porting::app_global = app;
	porting::initAndroid();
	porting::internal_storage = app->activity->internalDataPath;
	epro::mutex _queued_messages_mutex;
	queued_messages_mutex = &_queued_messages_mutex;
	std::deque<std::function<void()>> _events;
	events = &_events;

	auto strparams = porting::GetExtraParameters();
	std::vector<const char*> params;

	for(auto& param : strparams) {
		params.push_back(param.c_str());
	}
	//no longer needed after ndk 15c
	//app_dummy();
	retval = edopro_main(params.size(), (char**)params.data());

	porting::cleanupAndroid();
	_exit(retval);
}

extern "C" {
	JNIEXPORT void JNICALL Java_io_github_edo9300_edopro_EpNativeActivity_dualScreenSetActive(
		JNIEnv* env, jclass thiz, jboolean active) {
		porting::dualScreenSetActive(active);
	}

	JNIEXPORT void JNICALL Java_io_github_edo9300_edopro_EpNativeActivity_dualScreenClick(
		JNIEnv* env, jclass thiz, jint index) {
		porting::dualScreenQueue([index]() { porting::dualScreenClickIndex(index); });
	}

	JNIEXPORT void JNICALL Java_io_github_edo9300_edopro_EpNativeActivity_dualScreenSetNintendoLayout(
		JNIEnv* env, jclass thiz, jboolean nintendo) {
		porting::dualScreenSetNintendoLayout(nintendo);
	}

	JNIEXPORT void JNICALL Java_io_github_edo9300_edopro_EpNativeActivity_dualScreenTogglePanel(
		JNIEnv* env, jclass thiz) {
		porting::dualScreenQueue([]() { porting::dualScreenTogglePanel(); });
	}

	JNIEXPORT void JNICALL Java_io_github_edo9300_edopro_EpNativeActivity_dualScreenPickZone(
		JNIEnv* env, jclass thiz, jint bit) {
		porting::dualScreenQueue([bit]() { porting::dualScreenPickZone(bit); });
	}

	JNIEXPORT void JNICALL Java_io_github_edo9300_edopro_EpNativeActivity_dualScreenSetBindings(
		JNIEnv* env, jclass thiz, jintArray codes) {
		const auto n = env->GetArrayLength(codes);
		std::vector<int> v(static_cast<size_t>(n));
		env->GetIntArrayRegion(codes, 0, n, reinterpret_cast<jint*>(v.data()));
		porting::dualScreenSetBindings(v); // atomics: safe from the UI thread
	}

	JNIEXPORT void JNICALL Java_io_github_edo9300_edopro_EpNativeActivity_dualScreenCaptureButton(
		JNIEnv* env, jclass thiz, jboolean on) {
		porting::dualScreenCaptureButton(on);
	}

	JNIEXPORT void JNICALL Java_io_github_edo9300_edopro_EpNativeActivity_dualScreenSetPadOptions(
		JNIEnv* env, jclass thiz, jint speed, jint snap, jint hide_ms, jint deadzone, jboolean invert) {
		porting::dualScreenSetPadOptions(speed, snap, hide_ms, deadzone, invert);
	}

	JNIEXPORT void JNICALL Java_io_github_edo9300_edopro_EpNativeActivity_dualScreenSetAccent(
		JNIEnv* env, jclass thiz, jint argb) {
		const auto c = static_cast<uint32_t>(argb);
		porting::dualScreenQueue([c]() { porting::dualScreenSetAccent(c); });
	}

	JNIEXPORT void JNICALL Java_io_github_edo9300_edopro_EpNativeActivity_dualScreenSetting(
		JNIEnv* env, jclass thiz, jint index, jint value) {
		porting::dualScreenQueue([index, value]() { porting::dualScreenSetting(index, value); });
	}

	JNIEXPORT void JNICALL Java_io_github_edo9300_edopro_EpNativeActivity_dualScreenCombo(
		JNIEnv* env, jclass thiz, jint which, jint index) {
		porting::dualScreenQueue([which, index]() { porting::dualScreenSelectCombo(which, index); });
	}

	JNIEXPORT void JNICALL Java_io_github_edo9300_edopro_EpNativeActivity_dualScreenDeckCard(
		JNIEnv* env, jclass thiz, jint op, jint code) {
		porting::dualScreenQueue([op, code]() { porting::dualScreenDeckCard(op, code); });
	}

	JNIEXPORT void JNICALL Java_io_github_edo9300_edopro_EpNativeActivity_dualScreenEditDeckName(
		JNIEnv* env, jclass thiz) {
		porting::dualScreenQueue([]() { porting::dualScreenEditDeckName(); });
	}

	JNIEXPORT void JNICALL Java_io_github_edo9300_edopro_EpNativeActivity_dualScreenPile(
		JNIEnv* env, jclass thiz, jint which) {
		porting::dualScreenQueue([which]() { porting::dualScreenPile(which); });
	}

	JNIEXPORT void JNICALL Java_io_github_edo9300_edopro_EpNativeActivity_dualScreenPickCard(
		JNIEnv* env, jclass thiz, jint index, jboolean info_only) {
		porting::dualScreenQueue([index, info_only]() { porting::dualScreenPickCard(index, info_only); });
	}

	JNIEXPORT void JNICALL Java_io_github_edo9300_edopro_EpNativeActivity_dualScreenCardOp(
		JNIEnv*, jclass, jint index, jint op) {
		porting::dualScreenQueue([index, op]() { porting::dualScreenCardOp(index, op); });
	}

	JNIEXPORT void JNICALL Java_io_github_edo9300_edopro_EpNativeActivity_dualScreenCloseList(
		JNIEnv*, jclass) {
		porting::dualScreenQueue([]() { porting::dualScreenCloseList(); });
	}

	JNIEXPORT void JNICALL Java_io_github_edo9300_edopro_EpNativeActivity_dualScreenOpenPile(
		JNIEnv* env, jclass thiz, jint location) {
		porting::dualScreenQueue([location]() { porting::dualScreenOpenPile(location); });
	}

	JNIEXPORT void JNICALL Java_io_github_edo9300_edopro_EpNativeActivity_dualScreenRequestImage(
		JNIEnv* env, jclass thiz, jint code) {
		porting::dualScreenQueue([code]() { porting::dualScreenRequestImage(code); });
	}

	JNIEXPORT void JNICALL Java_io_github_edo9300_edopro_EpNativeActivity_dualScreenSetBackground(
		JNIEnv* env, jclass thiz, jintArray pixels, jint width, jint height, jboolean menu) {
		std::vector<uint32_t> data;
		if(pixels) {
			const auto len = env->GetArrayLength(pixels);
			if(len == width * height) {
				data.resize(static_cast<size_t>(len));
				env->GetIntArrayRegion(pixels, 0, len, reinterpret_cast<jint*>(data.data()));
			}
		}
		porting::dualScreenQueue([data = std::move(data), width, height, menu]() mutable {
			porting::dualScreenSetBackground(std::move(data), width, height, menu);
		});
	}

	JNIEXPORT void JNICALL Java_io_github_edo9300_edopro_EpNativeActivity_dualScreenSetKeyboard(
		JNIEnv* env, jclass thiz, jboolean open) {
		porting::dualScreenSetKeyboard(open);
	}

	JNIEXPORT void JNICALL Java_io_github_edo9300_edopro_EpNativeActivity_dualScreenSetScrolling(
		JNIEnv*, jclass, jboolean scrolling) {
		porting::dualScreenSetScrolling(scrolling);
	}

	JNIEXPORT void JNICALL Java_io_github_edo9300_edopro_EpNativeActivity_dualScreenChat(
		JNIEnv* env, jclass thiz) {
		porting::dualScreenQueue([]() { porting::dualScreenChat(); });
	}

	JNIEXPORT void JNICALL Java_io_github_edo9300_edopro_EpNativeActivity_dualScreenSearch(
		JNIEnv* env, jclass thiz) {
		porting::dualScreenQueue([]() { porting::dualScreenOpenSearch(); });
	}
}
