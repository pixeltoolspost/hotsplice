// SPDX-License-Identifier: GPL-3.0-only
#import "approval.hpp"
#include <algorithm>
#include <memory>

#import <AppKit/AppKit.h>
#import <CoreGraphics/CGSession.h>
#import <LocalAuthentication/LocalAuthentication.h>
#import <Security/Security.h>

namespace approval {
namespace {
NSData* data(std::span<const std::uint8_t> value) {
    return [NSData dataWithBytes:value.data() length:value.size()];
}

NSData* message(std::string_view value) {
    return [NSData dataWithBytes:value.data() length:value.size()];
}

Bytes bytes(NSData* value) {
    if (!value.length || value.length > 4096) throw OperationError{unavailable};
    const auto* start = static_cast<const std::uint8_t*>(value.bytes);
    return Bytes(start, start + value.length);
}

NSString* label(std::string_view value) {
    NSString* text = [[NSString alloc] initWithBytes:value.data() length:value.size() encoding:NSUTF8StringEncoding];
    if (!text) throw OperationError{unavailable};
    return text;
}

using Key = std::unique_ptr<std::remove_pointer_t<SecKeyRef>, decltype(&CFRelease)>;

Bytes public_bytes(SecKeyRef private_key) {
    const Key key(SecKeyCopyPublicKey(private_key), CFRelease);
    if (!key) throw OperationError{unavailable};
    return bytes(CFBridgingRelease(SecKeyCopyExternalRepresentation(key.get(), nullptr)));
}

void require_desktop() {
    NSDictionary* session = CFBridgingRelease(CGSessionCopyCurrentDictionary());
    if (![session[(__bridge NSString*)kCGSessionOnConsoleKey] boolValue]
        || ![session[(__bridge NSString*)kCGSessionLoginDoneKey] boolValue]) {
        throw OperationError{unavailable};
    }
}

bool review(NSString* details, bool enrollment, bool multiple=false) {
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
    if (@available(macOS 14.0, *)) {
        [NSApp activate];
    } else {
        [NSRunningApplication.currentApplication activateWithOptions:0];
    }
    NSAlert* alert = [[NSAlert alloc] init];
    alert.messageText = enrollment ? @"Set up Hot/Splice approval" :
        (multiple ? @"Review all fixes" : @"Review picture fix");
    alert.informativeText = enrollment ? @"Set up system approval for this Mac account."
                                       : @"Review the exact patch before authenticating.";
    [alert addButtonWithTitle:@"Continue"];
    NSButton* cancel = [alert addButtonWithTitle:@"Cancel"];
    alert.buttons.firstObject.keyEquivalent = @"";
    cancel.keyEquivalent = @"\r";
    if (details) {
        NSScrollView* view = [[NSScrollView alloc] initWithFrame:NSMakeRect(0, 0, 600, 350)];
        view.hasVerticalScroller = YES;
        NSTextView* text = [[NSTextView alloc] initWithFrame:view.bounds];
        text.editable = NO;
        text.autoresizingMask = NSViewWidthSizable;
        text.verticallyResizable = YES;
        text.textContainer.widthTracksTextView = YES;
        text.string = details;
        text.font = [NSFont systemFontOfSize:[NSFont systemFontSize]];
        view.documentView = text;
        alert.accessoryView = view;
    }
    return [alert runModal] == NSAlertFirstButtonReturn;
}

LAContext* context(NSString* reason) {
    LAContext* local = [[LAContext alloc] init];
    local.touchIDAuthenticationAllowableReuseDuration = 0;
    local.localizedReason = reason;
    if (![local canEvaluatePolicy:LAPolicyDeviceOwnerAuthentication error:nil]) throw OperationError{unavailable};
    return local;
}

NSData* enrollment_tag() {
    return [@"HotSplice user-present signing v1" dataUsingEncoding:NSUTF8StringEncoding];
}

NSDictionary* enrollment_query(LAContext* local) {
    return @{
        (__bridge NSString*)kSecClass: (__bridge NSString*)kSecClassKey,
        (__bridge NSString*)kSecAttrKeyType: (__bridge NSString*)kSecAttrKeyTypeECSECPrimeRandom,
        (__bridge NSString*)kSecAttrKeyClass: (__bridge NSString*)kSecAttrKeyClassPrivate,
        (__bridge NSString*)kSecAttrTokenID: (__bridge NSString*)kSecAttrTokenIDSecureEnclave,
        (__bridge NSString*)kSecAttrApplicationTag: enrollment_tag(),
        (__bridge NSString*)kSecUseDataProtectionKeychain: @YES,
        (__bridge NSString*)kSecUseAuthenticationContext: local,
        (__bridge NSString*)kSecReturnRef: @YES,
    };
}

Key find_key(LAContext* local) {
    CFTypeRef item = nullptr;
    const OSStatus status = SecItemCopyMatching((__bridge CFDictionaryRef)enrollment_query(local), &item);
    if (status == errSecItemNotFound) return Key(nullptr, CFRelease);
    if (status != errSecSuccess || !item) throw OperationError{unavailable};
    if (CFGetTypeID(item) != SecKeyGetTypeID()) {
        CFRelease(item);
        throw OperationError{unavailable};
    }
    return Key(static_cast<SecKeyRef>(const_cast<void*>(item)), CFRelease);
}

NSData* signature(SecKeyRef key, std::string_view statement) {
    CFErrorRef error = nullptr;
    NSData* result = CFBridgingRelease(SecKeyCreateSignature(key, kSecKeyAlgorithmECDSASignatureMessageX962SHA256,
        (__bridge CFDataRef)message(statement), &error));
    NSError* detail = CFBridgingRelease(error);
    if (!result) {
        const bool cancelled = [detail.domain isEqualToString:NSOSStatusErrorDomain] && detail.code == errSecUserCanceled;
        throw OperationError{cancelled ? declined : unavailable};
    }
    return result;
}
} // namespace

Bytes enroll() {
    @autoreleasepool {
        require_desktop();
        if (!review(nil, true)) throw OperationError{declined};
        LAContext* local = context(@"Set up Hot/Splice system approval.");
        Key key = find_key(local);
        if (!key) {
            id access = CFBridgingRelease(SecAccessControlCreateWithFlags(kCFAllocatorDefault,
                kSecAttrAccessibleWhenUnlockedThisDeviceOnly,
                kSecAccessControlPrivateKeyUsage | kSecAccessControlUserPresence, nullptr));
            if (!access) throw OperationError{unavailable};
            NSDictionary* attributes = @{
                (__bridge NSString*)kSecAttrKeyType: (__bridge NSString*)kSecAttrKeyTypeECSECPrimeRandom,
                (__bridge NSString*)kSecAttrKeySizeInBits: @256,
                (__bridge NSString*)kSecAttrTokenID: (__bridge NSString*)kSecAttrTokenIDSecureEnclave,
                (__bridge NSString*)kSecPrivateKeyAttrs: @{
                    (__bridge NSString*)kSecAttrIsPermanent: @YES,
                    (__bridge NSString*)kSecAttrApplicationTag: enrollment_tag(),
                    (__bridge NSString*)kSecAttrAccessControl: access,
                    (__bridge NSString*)kSecUseAuthenticationContext: local,
                },
            };
            key.reset(SecKeyCreateRandomKey((__bridge CFDictionaryRef)attributes, nullptr));
            if (!key) throw OperationError{unavailable};
            key = find_key(local);
            if (!key) throw OperationError{unavailable};
        }
        signature(key.get(), "HotSplice macOS enrollment v1");
        return public_bytes(key.get());
    }
}

Bytes sign(std::string_view statement, std::string_view details, bool multiple,
           std::span<const std::uint8_t> enrollment) {
    @autoreleasepool {
        require_desktop();
        LAContext* local = context(multiple ? @"Approve all Hot/Splice fixes you reviewed." :
            @"Approve the Hot/Splice picture fix you reviewed.");
        if (!review(label(details),false,multiple)) throw OperationError{declined};
        const auto key = find_key(local);
        if (!key || !std::ranges::equal(public_bytes(key.get()), enrollment)) throw OperationError{unavailable};
        return bytes(signature(key.get(), statement));
    }
}

bool verify(std::string_view statement, std::span<const std::uint8_t> enrollment,
            std::span<const std::uint8_t> receipt) {
    @autoreleasepool {
        if (enrollment.size() != 65 || enrollment.front() != 4 || receipt.size() > 80) return false;
        NSDictionary* attributes = @{
            (__bridge NSString*)kSecAttrKeyType: (__bridge NSString*)kSecAttrKeyTypeECSECPrimeRandom,
            (__bridge NSString*)kSecAttrKeyClass: (__bridge NSString*)kSecAttrKeyClassPublic,
            (__bridge NSString*)kSecAttrKeySizeInBits: @256,
        };
        const Key key(SecKeyCreateWithData((__bridge CFDataRef)data(enrollment),
            (__bridge CFDictionaryRef)attributes, nullptr), CFRelease);
        return key && SecKeyVerifySignature(key.get(), kSecKeyAlgorithmECDSASignatureMessageX962SHA256,
            (__bridge CFDataRef)message(statement), (__bridge CFDataRef)data(receipt), nullptr);
    }
}
} // namespace approval
