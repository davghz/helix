#import <UIKit/UIKit.h>
#include <notify.h>
#include <unistd.h>
#include "HelixPreferences.h"
#include "HelixStore.h"

@class PSSpecifier;
@interface PSListController : UIViewController
- (NSArray *)loadSpecifiersFromPlistName:(NSString *)name target:(id)target;
- (void)reloadSpecifiers;
@end

@interface HXSettingsController : PSListController
@end

@implementation HXSettingsController {
    NSArray *_helixRows;
    int _notification;
    BOOL _observing;
}
- (NSArray *)specifiers {
    if (!_helixRows) _helixRows = [self loadSpecifiersFromPlistName:@"Helix" target:self];
    return _helixRows;
}
- (void)viewWillAppear:(BOOL)animated {
    [super viewWillAppear:animated];
    if (!_observing) {
        __weak HXSettingsController *controller = self;
        _observing = notify_register_dispatch("com.davghz.helix.active", &_notification,
            dispatch_get_main_queue(), ^(int token) { [controller reloadSpecifiers]; }) == NOTIFY_STATUS_OK;
    }
    [self reloadSpecifiers];
}
- (void)dealloc {
    if (_observing) notify_cancel(_notification);
}
- (void)message:(NSString *)text {
    UIAlertController *alert = [UIAlertController alertControllerWithTitle:@"Helix" message:text
                                    preferredStyle:UIAlertControllerStyleAlert];
    [alert addAction:[UIAlertAction actionWithTitle:@"OK" style:UIAlertActionStyleDefault handler:nil]];
    [self presentViewController:alert animated:YES completion:nil];
}
- (id)saved:(PSSpecifier *)specifier {
    unsigned value;
    return hxSavedThreshold(&value) ? nil : @(value);
}
- (id)active:(PSSpecifier *)specifier {
    HXGenome *g = malloc(sizeof *g);
    if (!g) return @"Unavailable";
    int loaded = hxGenomeLoad(g);
    NSString *value = loaded < 0 ? @"Unavailable" : [@(g->threshold) stringValue];
    free(g);
    unsigned saved;
    if (hxSavedThreshold(&saved))
        return [value stringByAppendingString:@" (saved value invalid or unreadable)"];
    return value;
}
- (void)save:(id)value specifier:(PSSpecifier *)specifier {
    if (!value || hxWriteThreshold((__bridge CFTypeRef)value)) {
        [self message:@"Could not save the threshold. Select a whole number from 1 through 5."];
    }
    [self reloadSpecifiers];
}
- (UIAlertController *)thresholdResetAlert {
    UIAlertController *alert = [UIAlertController alertControllerWithTitle:@"Restore saved threshold to 3?"
        message:@"The checker will use 3 on its next run. Your learned history and quarantines are kept."
        preferredStyle:UIAlertControllerStyleAlert];
    [alert addAction:[UIAlertAction actionWithTitle:@"Cancel" style:UIAlertActionStyleCancel handler:nil]];
    [alert addAction:[UIAlertAction actionWithTitle:@"Restore threshold" style:UIAlertActionStyleDestructive
        handler:^(UIAlertAction *action) {
            [self restoreThreshold];
        }]];
    return alert;
}
- (void)restoreThreshold {
    if (hxWriteThreshold(NULL)) [self message:@"Could not restore the saved threshold."];
    [self reloadSpecifiers];
}
- (void)confirmReset:(PSSpecifier *)specifier {
    [self presentViewController:[self thresholdResetAlert] animated:YES completion:nil];
}
@end
