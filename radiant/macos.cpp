// macOS only, apart: CoreFoundation's MacTypes.h clashes with the editor's own names (Handle)
#ifdef __APPLE__
#include <initializer_list>
#include <CoreFoundation/CoreFoundation.h>

// macOS puts Start Dictation, Emoji & Symbols and AutoFill in any Edit menu: not this editor's.
// Set before the application starts, in its own defaults
void MacOS_noEditMenuExtras(){
	for ( const CFStringRef key : { CFSTR( "NSDisabledDictationMenuItem" ), CFSTR( "NSDisabledCharacterPaletteMenuItem" ) } )
		CFPreferencesSetAppValue( key, kCFBooleanTrue, kCFPreferencesCurrentApplication );
	for ( const CFStringRef key : { CFSTR( "NSAutoFillSystemInsertMenuEnabled" ), CFSTR( "NSAutoFillOrSystemInsertMenuEnabled" ) } )
		CFPreferencesSetAppValue( key, kCFBooleanFalse, kCFPreferencesCurrentApplication );
}
#endif
