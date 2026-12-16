.section .rodata.usb_camera_privacy,"a",%progbits
.global usb_camera_privacy_start
.global usb_camera_privacy_end
usb_camera_privacy_start:
    .incbin PRIVACY_JPEG_PATH
usb_camera_privacy_end:

.section .note.GNU-stack,"",%progbits
