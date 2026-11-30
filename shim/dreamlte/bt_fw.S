/* Samsung BCM4361 Bluetooth patch RAM (.hcd) from the phone's own system partition. Proprietary: kept local, never committed.
 * fw/bt_fw.hcd = firmware/samsung/bt/bcm4361B0_semco.hcd (the Wi-Fi OTP identifies the module as SEMCO r02j; murata is the fallback). */
	/* .data, not .rodata: start.o reaches its .data symbols with ADR (+-1 MiB), 135 KB more .rodata before them overflows that (gl78 link error) */
	.section .data.btfw, "aw"
	.balign 4
	.global bt_hcd
	.global bt_hcd_end
bt_hcd:
	.incbin "fw/bt_fw.hcd"
bt_hcd_end:
	.balign 4
