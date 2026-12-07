/*
 * NewSheep clean-room ATA boot driver (#365).
 *
 * This is a pointer-based classic 68k driver for the ROM ATA Manager.  It was
 * written from Apple's published Device Manager / ATA Manager interfaces and
 * the GPL NewSheep disk-driver behavior.  No Apple driver code was inspected or
 * used to produce this file.
 *
 * The disk-loader entry ABI is documented by TN1189.  ATA Manager calls the
 * secondary entry at image offset 8 with:
 *   A0 = first Apple_HFS partition-map entry
 *   D5 = DeviceIdentATA {reserved, bus, device, reserved}
 * Return D0 = {driver refnum, OSErr}.
 */

        .text
        .cpu 68020

        .equ    kMasterRefNum,      -54
        .equ    kMasterDriveNum,    8
        .equ    kSlaveRefNum,       -55
        .equ    kSlaveDriveNum,     9
        .equ    kMaxDrives,         4
        .equ    kDriverFlags,       0x6f00
        .equ    kDCEFlagsOpen,      0x6f20
        .equ    kDriverNeedTimeMask, 0x2000
        /* StartLib issues csCode=43 only when dCtlFlags advertises bit 2. */
        .equ    kDriverGestaltEnableMask, 0x0004
        .equ    kDCEFlagsInstalled, (kDCEFlagsOpen | kDriverGestaltEnableMask)

        .equ    noErr,              0
        .equ    controlErr,         -17
        .equ    statusErr,          -18
        .equ    closeErr,           -24
        .equ    ioErr,              -36
        .equ    wPrErr,             -44
        .equ    paramErr,           -50
        .equ    nsDrvErr,           -56
        .equ    memFullErr,         -108

        .equ    dCtlPosition,       16
        .equ    dCtlStorage,        20

        .equ    ioTrap,             6
        .equ    ioVRefNum,          22
        .equ    ioBuffer,           32
        .equ    ioReqCount,         36
        .equ    ioActCount,         40
        .equ    csCode,             26
        .equ    csParam,            28

        /* Driver-private system-heap record, extending DrvSts2. */
        .equ    stWriteProt,        2
        .equ    stDiskInPlace,      3
        .equ    stInstalled,        4
        .equ    stQLink,            6
        .equ    stQType,            10
        .equ    stDriveSizeLo,      18
        .equ    stDriveSizeHi,      20
        .equ    stDriveType,        22
        .equ    stDriveManf,        24
        .equ    stDriveChar,        26
        .equ    stPartitionStart,   30
        .equ    stDeviceID,         34
        .equ    stPartitionCount,   38
        .equ    stMapIndex,         42
        .equ    stSize,             44

        /*
         * Offset 0 is the legacy primary entry.  Offset 8 is the secondary
         * entry used by ATA Manager > 1.0.  The ATA 0/1 loader admits that
         * entry only when the word immediately before it carries the D0/D1
         * compatibility marker.  Keep both entries independently callable.
         */
primary_entry:
        bra.w   install
        nop
        .word   0xd0d1
secondary_entry:
        bra.w   install

        /*
         * The ROM calls us from a pointer block whose allocator metadata and
         * low-address install scratch are adjacent to the two loader entries.
         * Keep the resident install/driver body past the first 256 bytes.  The
         * entries branch here before any allocation, so later system-heap
         * activity cannot overwrite instructions that are still executing.
         */
        .org    0x100
install:
        movem.l %d1-%d7/%a0-%a6,-(%sp)

        /* DeviceIdentATA -> ataPBDeviceID: 00 00 device bus. */
        move.l  %d5,%d6
        lsr.l   #8,%d6
        ror.w   #8,%d6

        /*
         * Give each physical ATA device a disjoint Device Manager identity.
         * The system driver already loaded for device 0 owns refnum -54 and
         * drive 8; reusing either identity for device 1 corrupts its DCE/DQE.
         */
        lea     install_refnum(%pc),%a1
        move.w  #kMasterRefNum,(%a1)
        lea     install_drive_base(%pc),%a1
        move.w  #kMasterDriveNum,(%a1)
        btst    #8,%d6                  /* ataPBDeviceID device byte */
        beq.s   install_identity_ready
        lea     install_refnum(%pc),%a1
        move.w  #kSlaveRefNum,(%a1)
        lea     install_drive_base(%pc),%a1
        move.w  #kSlaveDriveNum,(%a1)
install_identity_ready:
		/*
		 * Device 1 is also used by fixed installer targets, so bus position is
		 * not a media-kind contract. Ask the device for IDENTIFY word 0 and
		 * default to fixed if that optional classification read fails; this keeps
		 * an old/foreign ATA target safe instead of enabling a false Finder Eject.
		 */
		bsr.w   identify_device_kind

        /*
         * TN1189 says the supplied A0 map pointer is borrowed storage and is
         * generally ignored by drivers.  Read the APM through the real ATA
         * manager and retain every bounded Apple_HFS entry's published fields.
         */
        bsr.w   scan_partition_map
        tst.w   %d0
        bne.w   install_return_error

        /* Install a pointer-based DCE at the conventional ATA refnum. */
        lea     driver_header(%pc),%a0
        moveq   #0,%d0
        move.w  install_refnum(%pc),%d0
        .word   0xa43d                   /* _DrvrInstallReserveMem */
        tst.w   %d0
        bne.w   install_return_error

        /* UnitTable[~refnum] is a handle to the freshly allocated DCE. */
        movea.l 0x011c:w,%a1
        moveq   #0,%d0
        move.w  install_refnum(%pc),%d0
        not.w   %d0
        lsl.w   #2,%d0
        movea.l 0(%a1,%d0.w),%a1
        tst.l   %a1
        beq.w   install_unit_empty
        movea.l (%a1),%a5
        tst.l   %a5
        beq.w   install_unit_empty
        lea     driver_header(%pc),%a0
        move.l  %a0,(%a5)
        move.w  #kDCEFlagsInstalled,%d0
        btst    #8,%d6
        bne.s   install_dce_flags_ready
        andi.w  #0xdfff,%d0               /* boot device needs no late announce */
install_dce_flags_ready:
        move.w  %d0,4(%a5)

        /*
         * The loader's successful driver pointer block stays resident in the
         * system heap. Keep the bounded DQE array in that block: an independent early
         * NewPtrSys allocation can collide with the loader block's metadata.
         */
        lea     drive_records(%pc),%a6
        movea.l %a6,%a1
        moveq   #((stSize * kMaxDrives) / 4)-1,%d0
install_clear_drive_records:
        clr.l   (%a1)+
        dbra    %d0,install_clear_drive_records

        moveq   #0,%d4
install_build_drive:
        lea     drive_records(%pc),%a6
        move.l  %d4,%d0
        mulu.w  #stSize,%d0
        adda.l  %d0,%a6
        move.b  #8,stDiskInPlace(%a6)    /* fixed disk */
		/* DriveStatus uses 1 for present/ejectable and 8 for fixed. Finder
		 * consumes this record rather than ATA IDENTIFY directly, so publish the
		 * device's measured word-0 bit without assuming every slave is removable. */
		tst.b   install_removable(%pc)
		beq.s   install_media_kind_ready
		move.b  #1,stDiskInPlace(%a6)
install_media_kind_ready:
        move.b  #1,stInstalled(%a6)
        move.w  #1,stQType(%a6)          /* hard20 */

        lea     install_snapshots(%pc),%a4
        move.l  %d4,%d0
        mulu.w  #14,%d0
        adda.l  %d0,%a4

        /* pmPartStatus bit 5 clear means locked media. */
        btst    #5,11(%a4)
        bne.s   install_writable
        move.b  #0x80,stWriteProt(%a6)
install_writable:
        move.l  4(%a4),%d1
        move.l  %d1,stPartitionCount(%a6)
        move.w  %d1,stDriveSizeLo(%a6)
        swap    %d1
        move.w  %d1,stDriveSizeHi(%a6)
        /*
         * Published DrvSts2 characteristics for the fixed ATA presentation.
         * Startup's public drive-status consumer distinguishes this record
         * from an unspecified/legacy device; zero is not a neutral value.
         */
        move.w  #8,stDriveType(%a6)
        move.w  #0x0100,stDriveManf(%a6)
        move.w  #0x0101,stDriveChar(%a6)
        move.l  (%a4),stPartitionStart(%a6)
        move.l  %d6,stDeviceID(%a6)
        move.w  12(%a4),stMapIndex(%a6)

        /* The guest ROM owns the actual queue link. */
        moveq   #0,%d0
        move.w  install_refnum(%pc),%d0
        moveq   #0,%d1
        move.w  install_drive_base(%pc),%d1
        add.w   %d4,%d1
        swap    %d1
        or.l    %d1,%d0
        lea     stQLink(%a6),%a0
        .word   0xa04e                   /* _AddDrive */
        addq.w  #1,%d4
        cmp.w   install_count(%pc),%d4
        bcs.w   install_build_drive

        lea     drive_records(%pc),%a6
        move.l  %a6,dCtlStorage(%a5)

        /*
         * BootDrive names the startup device, not every ATA device.  Device 0
         * is the boot candidate; loading device 1 must leave that choice alone.
         */
        btst    #8,%d6
        bne.s   install_leave_boot_drive
        move.w  install_drive_base(%pc),%d0
        move.w  %d0,0x0210:w
install_leave_boot_drive:

        /*
         * Register only after the DCE and drive record are complete.  ATA
         * Manager may synchronously notify its family expert during this call;
         * that guest code must be able to query a fully initialized driver.
         * ataPBHdr is 48 bytes; a version-1 ataDrvrRegister is 96 bytes.
         */
        lea     -96(%sp),%sp
        movea.l %sp,%a2
        movea.l %a2,%a1
        moveq   #23,%d1
install_zero_register_pb:
        clr.l   (%a1)+
        dbra    %d1,install_zero_register_pb
        move.b  #1,6(%a2)                /* ataPBVers */
        move.b  #0x85,18(%a2)            /* ATA_DrvrRegister */
        move.l  %d6,24(%a2)              /* ataPBDeviceID */
        move.w  install_refnum(%pc),48(%a2)
        movea.l %sp,%a3
        move.l  %a2,-(%sp)
        .word   0xaaf1                   /* _ATADispatch (Pascal stack call) */
        movea.l %a3,%sp
        moveq   #0,%d0
        move.w  16(%a2),%d0              /* ataPBResult */
        lea     96(%sp),%sp
        tst.w   %d0
        bne.w   install_return_error

        /*
         * Announce the new HFS drive after it is registered.  AddDrive only
         * links the DQE; the published disk-driver contract separately
         * requires a diskEvt so the startup/File Manager path examines it.
         */
        moveq   #0,%d4
install_post_event:
        moveq   #0,%d0
        move.w  install_drive_base(%pc),%d0
        add.w   %d4,%d0
        movea.w #7,%a0                   /* diskEvt */
        .word   0xa02f                   /* _PostEvent */
        addq.w  #1,%d4
        cmp.w   install_count(%pc),%d4
        bcs.s   install_post_event

        moveq   #0,%d0
        move.w  install_refnum(%pc),%d0
        swap    %d0                      /* refnum in high word, noErr */
        bra.s   install_done

install_unit_empty:
        moveq   #-22,%d0
        bra.s   install_return_error
install_no_memory:
        moveq   #memFullErr,%d0
install_return_error:
        andi.l  #0x0000ffff,%d0          /* error in low word; high word zero */
install_done:
        movem.l (%sp)+,%d1-%d7/%a0-%a6
        rts

/*
 * Read the APM through ATA_ExecIO and snapshot up to kMaxDrives Apple_HFS entries.
 * D6 is the ATA device ID.  The bounded map count rejects malformed media.
 */
scan_partition_map:
        lea     install_count(%pc),%a5
        clr.w   (%a5)
        moveq   #1,%d3
        lea     partition_buffer(%pc),%a4
scan_partition_entry:
        bsr.w   read_physical_sector
        tst.w   %d0
        bne.s   scan_partition_done
        cmpi.w  #0x504d,(%a4)            /* 'PM' */
        bne.s   scan_partition_bad
        cmpi.l  #0x4170706c,48(%a4)      /* 'Appl' */
        bne.s   scan_partition_next
        cmpi.l  #0x655f4846,52(%a4)      /* 'e_HF' */
        bne.s   scan_partition_next
        cmpi.w  #0x5300,56(%a4)          /* 'S\0' */
        bne.s   scan_partition_next

        moveq   #0,%d0
        move.w  (%a5),%d0
        cmpi.w  #kMaxDrives,%d0
        bcc.s   scan_partition_next
        mulu.w  #14,%d0
        lea     install_snapshots(%pc),%a0
        adda.l  %d0,%a0
        move.l  8(%a4),(%a0)             /* pmPyPartStart */
        move.l  12(%a4),4(%a0)           /* pmPartBlkCnt */
        move.l  88(%a4),8(%a0)           /* pmPartStatus */
        move.w  %d3,12(%a0)              /* one-based map entry */
        addq.w  #1,(%a5)

scan_partition_next:
        move.l  4(%a4),%d7               /* pmMapBlkCnt */
        cmpi.l  #64,%d7
        bhi.s   scan_partition_bad
        addq.l  #1,%d3
        cmp.l   %d7,%d3
        ble.s   scan_partition_entry
        tst.w   (%a5)
        beq.s   scan_partition_bad
        moveq   #noErr,%d0
        rts
scan_partition_bad:
        moveq   #ioErr,%d0
scan_partition_done:
        rts

/*
 * Read physical sector D3 into A4 with the manager's version-1 ATA_ExecIO PB.
 */
read_physical_sector:
        lea     -96(%sp),%sp
        movea.l %sp,%a2
        movea.l %a2,%a1
        moveq   #23,%d1
read_physical_zero_pb:
        clr.l   (%a1)+
        dbra    %d1,read_physical_zero_pb
        move.b  #1,6(%a2)                /* ataPBVers */
        move.b  #1,18(%a2)               /* ATA_ExecIO */
        move.w  #0x2000,20(%a2)          /* ATA direction in */
        move.l  %d6,24(%a2)
        move.l  #5000,28(%a2)
        move.l  #512,52(%a2)             /* BlindTxSize */
        move.l  %a4,56(%a2)
        move.l  #512,60(%a2)
        move.b  #1,73(%a2)
        move.b  %d3,74(%a2)
        move.l  %d3,%d1
        lsr.l   #8,%d1
        move.w  %d1,76(%a2)
        move.l  %d3,%d1
        lsr.l   #8,%d1
        lsr.l   #8,%d1
        lsr.l   #8,%d1
        andi.b  #0x0f,%d1
        ori.b   #0xe0,%d1                /* LBA mode + device 0 */
        move.l  %d6,%d0
        lsr.l   #8,%d0
        andi.b  #1,%d0
        lsl.b   #4,%d0
        or.b    %d0,%d1
        move.b  %d1,78(%a2)
        move.b  #0x20,79(%a2)

        movea.l %sp,%a3
        move.l  %a2,-(%sp)
        .word   0xaaf1                   /* _ATADispatch */
        movea.l %a3,%sp
        moveq   #0,%d0
        move.w  16(%a2),%d0
        tst.w   %d0
        bne.s   read_physical_done
        cmpi.l  #512,64(%a2)
        beq.s   read_physical_done
        moveq   #ioErr,%d0
read_physical_done:
        lea     96(%sp),%sp
        rts

/*
 * Classify the target from IDENTIFY DEVICE word 0 bit 7. The transfer buffer
 * keeps ATA's low-byte-first wire order; the byte test below avoids silently
 * interpreting that pair as a native big-endian 68k word. Failure deliberately
 * leaves the default fixed classification; partition reads still decide
 * installability.
 */
identify_device_kind:
		lea     install_removable(%pc),%a1
		clr.b   (%a1)
		lea     -96(%sp),%sp
		movea.l %sp,%a2
		movea.l %a2,%a1
		moveq   #23,%d1
identify_zero_pb:
		clr.l   (%a1)+
		dbra    %d1,identify_zero_pb
		lea     identify_buffer(%pc),%a4
		move.b  #1,6(%a2)                /* ataPBVers */
		move.b  #1,18(%a2)               /* ATA_ExecIO */
		move.w  #0x2000,20(%a2)          /* ATA direction in */
		move.l  %d6,24(%a2)
		move.l  #5000,28(%a2)
		move.l  #512,52(%a2)             /* BlindTxSize */
		move.l  %a4,56(%a2)
		move.l  #512,60(%a2)
		move.l  %d6,%d0
		lsr.l   #8,%d0
		andi.b  #1,%d0
		lsl.b   #4,%d0
		ori.b   #0xe0,%d0                /* LBA mode + selected device */
		move.b  %d0,78(%a2)
		move.b  #0xec,79(%a2)            /* IDENTIFY DEVICE */
		movea.l %sp,%a3
		move.l  %a2,-(%sp)
		.word   0xaaf1                   /* _ATADispatch */
		movea.l %a3,%sp
		move.w  16(%a2),%d0              /* ataPBResult */
		bne.s   identify_done
		cmpi.l  #512,64(%a2)
		bne.s   identify_done
		/* ATA IDENTIFY words are transferred low byte first. Testing the first
		 * byte's high bit reads standard word-0 bit 7 directly; a 68k word load
		 * would see bytes 80 00 as 8000 and require register bit 15 instead. */
		btst    #7,(%a4)
		beq.s   identify_done
		lea     install_removable(%pc),%a1
		move.b  #1,(%a1)
identify_done:
		lea     96(%sp),%sp
		rts

        .even
driver_header:
        .word   kDriverFlags
        .word   60                      /* ticks between Event Manager accRun calls */
        .word   0                       /* event mask */
        .word   0                       /* menu */
        .word   driver_open-driver_header
        .word   driver_prime-driver_header
        .word   driver_control-driver_header
        .word   driver_status-driver_header
        .word   driver_close-driver_header
        .byte   8
        .ascii  ".ATADisk"
        .even

driver_open:
        moveq   #noErr,%d0
        rts

/* Select the DQE-private partition record named by ioVRefNum (base..N).
 * Calls that do not carry a drive number retain the boot record for compatibility. */
select_drive_record:
        movea.l dCtlStorage(%a1),%a2
        tst.l   %a2
        beq.s   select_drive_done
        moveq   #0,%d0
        move.w  ioVRefNum(%a0),%d0
        sub.w   install_drive_base(%pc),%d0
        bcs.s   select_drive_done
        cmp.w   install_count(%pc),%d0
        bcc.s   select_drive_done
        mulu.w  #stSize,%d0
        adda.l  %d0,%a2
select_drive_done:
        rts

/*
 * Synchronous aligned I/O through ATA_ExecIO.  The Device Manager supplies
 * A0=IOParam and A1=DCE.  dCtlPosition is already adjusted for ioPosMode.
 */
driver_prime:
        movem.l %d1-%d7/%a0-%a6,-(%sp)
        movea.l %a0,%a4
        movea.l %a1,%a5
        bsr.w   select_drive_record
        movea.l %a2,%a6
        tst.l   %a6
        beq.w   prime_no_drive
        clr.l   ioActCount(%a4)

        move.l  ioReqCount(%a4),%d6
        move.l  dCtlPosition(%a5),%d3
        move.l  %d6,%d1
        or.l    %d3,%d1
        andi.l  #0x1ff,%d1
        bne.w   prime_param
        tst.l   %d6
        beq.w   prime_success_zero

        move.w  ioTrap(%a4),%d1
        andi.w  #0x00ff,%d1
        cmpi.w  #2,%d1
        beq.s   prime_read
        cmpi.w  #3,%d1
        bne.w   prime_param
        tst.b   stWriteProt(%a6)
        bne.w   prime_write_protected
        move.w  #0x1000,%d7              /* ATA direction out */
        moveq   #0x30,%d5                /* WRITE SECTORS */
        bra.s   prime_direction_ready
prime_read:
        move.w  #0x2000,%d7              /* ATA direction in */
        moveq   #0x20,%d5                /* READ SECTORS */
prime_direction_ready:
        moveq   #0,%d1
        tst.w   raw_io_enabled(%pc)
        bne.s   prime_position_ready
        move.l  stPartitionStart(%a6),%d1
prime_position_ready:
        lsr.l   #8,%d3
        lsr.l   #1,%d3                   /* logical byte offset -> sectors */
        add.l   %d1,%d3                  /* partition-relative or physical LBA */
        movea.l ioBuffer(%a4),%a3

/*
 * ATA's sector-count task-file byte represents at most 255 sectors here, while
 * Device Manager requests are not so bounded (the System loader asks for
 * 0x2d000 bytes / 360 sectors).  Complete one Device Manager request as a
 * sequence of synchronous ATA_ExecIO chunks and accumulate its public result.
 */
prime_chunk:
        move.l  %d6,%d4
        lsr.l   #8,%d4
        lsr.l   #1,%d4                   /* remaining sectors */
        cmpi.l  #255,%d4
        bls.s   prime_chunk_sized
        move.l  #255,%d4
prime_chunk_sized:
        move.l  %d4,%d2
        lsl.l   #8,%d2
        lsl.l   #1,%d2                   /* chunk bytes */

        lea     -96(%sp),%sp
        movea.l %sp,%a2
        movea.l %a2,%a1
        moveq   #23,%d1
prime_zero_pb:
        clr.l   (%a1)+
        dbra    %d1,prime_zero_pb
        move.b  #1,6(%a2)                /* ataPBVers */
        move.b  #1,18(%a2)               /* ATA_ExecIO */
        move.w  %d7,20(%a2)              /* ataPBFlags */
        move.l  stDeviceID(%a6),24(%a2)
        move.l  #5000,28(%a2)
        move.l  #512,52(%a2)             /* BlindTxSize */
        move.l  %a3,56(%a2)
        move.l  %d2,60(%a2)
        move.b  %d4,73(%a2)              /* sector count */
        move.b  %d3,74(%a2)              /* LBA 0..7 */
        move.l  %d3,%d1
        lsr.l   #8,%d1
        move.w  %d1,76(%a2)              /* LBA 8..23, documented BE word */
        move.l  %d3,%d1
        lsr.l   #8,%d1
        lsr.l   #8,%d1
        lsr.l   #8,%d1
        andi.b  #0x0f,%d1
        ori.b   #0xe0,%d1                /* LBA mode + device 0 */
        move.l  stDeviceID(%a6),%d0
        lsr.l   #8,%d0
        andi.b  #1,%d0
        lsl.b   #4,%d0
        or.b    %d0,%d1
        move.b  %d1,78(%a2)
        move.b  %d5,79(%a2)

        movea.l %sp,%a3
        move.l  %a2,-(%sp)
        .word   0xaaf1                   /* _ATADispatch */
        movea.l %a3,%sp
        moveq   #0,%d0
        move.w  16(%a2),%d0
        tst.w   %d0
        bne.s   prime_pb_done
        move.l  64(%a2),%d1              /* ataActualTxCnt */
        cmp.l   %d2,%d1
        bne.s   prime_short_transfer
        add.l   %d1,ioActCount(%a4)
        add.l   %d1,dCtlPosition(%a5)
        sub.l   %d1,%d6
        movea.l 56(%a2),%a3
        adda.l  %d1,%a3
        add.l   %d4,%d3
        bra.s   prime_pb_done
prime_short_transfer:
        moveq   #ioErr,%d0
prime_pb_done:
        lea     96(%sp),%sp
        tst.w   %d0
        bne.s   prime_done
        tst.l   %d6
        bne.w   prime_chunk
        bra.s   prime_done

prime_success_zero:
        moveq   #noErr,%d0
        bra.s   prime_done
prime_no_drive:
        moveq   #nsDrvErr,%d0
        bra.s   prime_done
prime_param:
        moveq   #paramErr,%d0
        bra.s   prime_done
prime_write_protected:
        moveq   #wPrErr,%d0
prime_done:
        movem.l (%sp)+,%d1-%d7/%a0-%a6
        bra.w   io_return

driver_control:
        /*
         * Device Manager dispatchers retain live state in the nonvolatile
         * 68k registers across a driver call.  Prime already preserves them;
         * Control and Status must do the same even on an error return.
         */
        movem.l %d1-%d7/%a2-%a6,-(%sp)
        move.w  csCode(%a0),%d0
        cmpi.w  #1,%d0                   /* KillIO */
        beq.w   control_noerr
        cmpi.w  #65,%d0                  /* accRun: Event Manager is now live */
        beq.s   control_announce
        bsr.w   select_drive_record
        tst.l   %a2
        beq.w   control_nsdrv
        move.w  csCode(%a0),%d0
        cmpi.w  #5,%d0                   /* Verify */
        beq.w   control_noerr
        cmpi.w  #6,%d0                   /* Format */
        beq.s   control_format
        cmpi.w  #7,%d0                   /* Eject removable medium */
        beq.w   control_eject
        cmpi.w  #17,%d0                  /* Enable/disable physical-disk I/O */
        beq.w   control_physical_io
        cmpi.w  #23,%d0                  /* Get drive info */
        beq.w   control_drive_info
        cmpi.w  #24,%d0                  /* Get partition size */
        beq.w   control_partition_size
        moveq   #controlErr,%d0
        bra.w   control_done
control_announce:
        /*
         * The install-time diskEvt precedes Event Manager initialization and
         * is discarded during startup.  dNeedTime asks the guest Event Manager
         * for one late callback.  Announce every partition, then clear the DCE
         * bit so this remains a one-shot producer rather than an event flood.
         */
        movea.l %a0,%a4
        movea.l %a1,%a5
        andi.w  #0xdfff,4(%a5)
        moveq   #0,%d4
control_announce_drive:
        moveq   #0,%d0
        move.w  install_drive_base(%pc),%d0
        add.w   %d4,%d0
        movea.w #7,%a0                   /* diskEvt */
        .word   0xa02f                   /* _PostEvent */
        addq.w  #1,%d4
        cmp.w   install_count(%pc),%d4
        bcs.s   control_announce_drive
        movea.l %a4,%a0
        movea.l %a5,%a1
        bra.w   control_noerr
control_format:
        tst.b   stWriteProt(%a2)
        bne.w   control_wpr
        bra.w   control_noerr
control_eject:
		/* A fixed disk cannot be ejected. The removable slave owns a real
		 * ATA MEDIA EJECT transaction; only after ATA Manager reports success
		 * do we clear every partition record for that physical medium. */
		cmpi.b  #8,stDiskInPlace(%a2)
		beq.w   control_nsdrv
		movea.l %a2,%a6
		movea.l %a0,%a4
		movea.l %a1,%a5
		lea     -96(%sp),%sp
		movea.l %sp,%a2
		movea.l %a2,%a1
		moveq   #23,%d1
control_eject_zero_pb:
		clr.l   (%a1)+
		dbra    %d1,control_eject_zero_pb
		move.b  #1,6(%a2)                /* ataPBVers */
		move.b  #1,18(%a2)               /* ATA_ExecIO */
		move.l  stDeviceID(%a6),24(%a2)
		move.l  #5000,28(%a2)
		move.b  #0xf0,78(%a2)             /* LBA + device 1 */
		move.b  #0xed,79(%a2)             /* MEDIA EJECT */
		movea.l %sp,%a3
		move.l  %a2,-(%sp)
		.word   0xaaf1                   /* _ATADispatch (Pascal stack call) */
		movea.l %a3,%sp
		moveq   #0,%d0
		move.w  16(%a2),%d0              /* ataPBResult */
		lea     96(%sp),%sp
		movea.l %a4,%a0
		movea.l %a5,%a1
		tst.w   %d0
		bne.s   control_done
		lea     drive_records(%pc),%a3
		moveq   #0,%d1
		move.w  install_count(%pc),%d1
		subq.w  #1,%d1
control_eject_clear_records:
		clr.b   stDiskInPlace(%a3)
		adda.w  #stSize,%a3
		dbra    %d1,control_eject_clear_records
		bra.s   control_noerr
control_drive_info:
        move.l  #0x00000601,csParam(%a0)
        bra.s   control_noerr
control_partition_size:
        move.l  stPartitionCount(%a2),csParam(%a0)
        bra.s   control_noerr
control_physical_io:
        move.w  csParam(%a0),%d0
        cmpi.w  #1,%d0
        bhi.s   control_param
        lea     raw_io_enabled(%pc),%a3
        move.w  %d0,(%a3)
control_noerr:
        moveq   #noErr,%d0
        bra.s   control_done
control_nsdrv:
        moveq   #nsDrvErr,%d0
        bra.s   control_done
control_wpr:
        moveq   #wPrErr,%d0
        bra.s   control_done
control_param:
        moveq   #paramErr,%d0
control_done:
        movem.l (%sp)+,%d1-%d7/%a2-%a6
        bra.w   io_return

driver_status:
        movem.l %d1-%d7/%a2-%a6,-(%sp)
        move.w  csCode(%a0),%d0
        bsr.w   select_drive_record
        tst.l   %a2
        beq.w   status_nsdrv
        move.w  csCode(%a0),%d0
        cmpi.w  #8,%d0                   /* Get drive status */
        beq.w   status_drive
        cmpi.w  #43,%d0                  /* Driver gestalt */
        beq.s   status_gestalt
        cmpi.w  #44,%d0                  /* Get startup partition */
        beq.w   status_startup
        moveq   #statusErr,%d0
        bra.w   status_done

status_drive:
        movea.l %a2,%a3
        lea     csParam(%a0),%a2
        moveq   #10,%d1
status_drive_copy:
        move.w  (%a3)+,(%a2)+
        dbra    %d1,status_drive_copy
        bra.w   status_noerr

status_gestalt:
        lea     csParam(%a0),%a3
        move.l  (%a3),%d0
        cmpi.l  #0x76657273,%d0          /* 'vers' */
        beq.s   gestalt_version
        cmpi.l  #0x64657674,%d0          /* 'devt' */
        beq.s   gestalt_device
        cmpi.l  #0x696e7466,%d0          /* 'intf' */
        beq.s   gestalt_interface
        cmpi.l  #0x73796e63,%d0          /* 'sync' */
        beq.s   gestalt_true
        cmpi.l  #0x626f6f74,%d0          /* 'boot' */
        beq.s   gestalt_boot
        cmpi.l  #0x64767266,%d0          /* 'dvrf' */
        beq.w   gestalt_device_reference
        cmpi.l  #0x77696465,%d0          /* 'wide' */
        beq.w   gestalt_false
        cmpi.l  #0x70757267,%d0          /* 'purg' */
        beq.w   gestalt_false
        cmpi.l  #0x656a6563,%d0          /* 'ejec' */
        beq.w   gestalt_eject
        moveq   #statusErr,%d0
        bra.w   status_done
gestalt_version:
        move.l  #0x00010000,4(%a3)
        bra.w   status_noerr
gestalt_device:
        move.l  #0x6469736b,4(%a3)       /* 'disk' */
        bra.w   status_noerr
gestalt_interface:
        move.l  #0x61746120,4(%a3)       /* 'ata ' (kdgATAIntf) */
        bra.w   status_noerr
gestalt_true:
        move.l  #0x01000000,4(%a3)       /* Boolean in high byte */
        bra.w   status_noerr
gestalt_boot:
        /*
         * DriverGestaltBootResponse is four bytes:
         *   { ATA bus, opaque partition, SIMSlot=$20, ATA device }.
         * DeviceIdentATA is stored as 00 00 device bus.
         */
        move.l  stDeviceID(%a2),%d1
        moveq   #0,%d0
        move.b  %d1,%d0                  /* extDev = ATA bus */
        lsl.l   #8,%d0
        lsl.l   #8,%d0
        lsl.l   #8,%d0
        moveq   #0,%d1
        move.w  stMapIndex(%a2),%d1
        andi.l  #0x000000ff,%d1
        lsl.l   #8,%d1
        lsl.l   #8,%d1
        or.l    %d1,%d0                  /* partition = APM index */
        ori.l   #0x00002000,%d0          /* ATA SIMSlot */
        move.l  stDeviceID(%a2),%d1
        lsr.l   #8,%d1
        andi.l  #0x000000ff,%d1
        or.l    %d1,%d0                  /* SIMsRSRC = ATA device */
        move.l  %d0,4(%a3)
        bra.w   status_noerr
gestalt_device_reference:
        /*
         * kdgDeviceReference for kdgATAIntf is DeviceIdentATA, not the
         * ATA Manager's ataDeviceID.  Convert 00 00 device bus to
         * {kBusTypeATA=1, bus, device, 0}.
         */
        move.l  stDeviceID(%a2),%d1
        moveq   #0,%d0
        move.b  %d1,%d0                  /* bus */
        lsl.l   #8,%d0
        lsl.l   #8,%d0
        move.l  stDeviceID(%a2),%d1
        lsr.l   #8,%d1
        andi.l  #0x000000ff,%d1          /* device */
        lsl.l   #8,%d1
        or.l    %d1,%d0
        ori.l   #0x01000000,%d0
        move.l  %d0,4(%a3)
        bra.w   status_noerr
gestalt_false:
        clr.l   4(%a3)
        bra.w   status_noerr
gestalt_eject:
        move.l  #0x00030003,4(%a3)
        bra.w   status_noerr

status_startup:
        /*
         * Return true for any published drive, or for any physical partition start
         * when ioVRefNum is zero.  The result lives in csParam[0].
         */
        tst.w   ioVRefNum(%a0)
        beq.s   status_startup_by_block
        clr.l   csParam(%a0)
        moveq   #0,%d1
        move.w  ioVRefNum(%a0),%d1
        sub.w   install_drive_base(%pc),%d1
        bcs.s   status_nsdrv
        cmp.w   install_count(%pc),%d1
        bcc.s   status_nsdrv
        move.l  #1,csParam(%a0)
        bra.s   status_noerr
status_startup_by_block:
        move.l  csParam(%a0),%d0
        clr.l   csParam(%a0)
        lea     drive_records(%pc),%a3
        moveq   #0,%d1
        move.w  install_count(%pc),%d1
        subq.w  #1,%d1
status_startup_block_loop:
        cmp.l   stPartitionStart(%a3),%d0
        beq.s   status_startup_block_found
        adda.w  #stSize,%a3
        dbra    %d1,status_startup_block_loop
        bra.s   status_noerr
status_startup_block_found:
        move.l  #1,csParam(%a0)
status_noerr:
        moveq   #noErr,%d0
        bra.s   status_done
status_nsdrv:
        moveq   #nsDrvErr,%d0
status_done:
        movem.l (%sp)+,%d1-%d7/%a2-%a6
        bra.w   io_return

driver_close:
        moveq   #closeErr,%d0
        rts

/*
 * Standard queued/no-queue Device Manager completion path, behaviorally
 * matching NewSheep's GPL generic disk driver.
 */
io_return:
        move.l  %d1,-(%sp)
        move.w  ioTrap(%a0),%d1
        btst    #9,%d1
        beq.s   io_queued
        tst.w   %d0
        ble.s   io_noqueue_result
        clr.w   %d0
io_noqueue_result:
        move.w  %d0,16(%a0)
        move.l  (%sp)+,%d1
        rts
io_queued:
        tst.w   %d0
        ble.s   io_queue_result
        clr.w   %d0
io_queue_result:
        move.l  (%sp)+,%d1
        move.l  0x08fc:w,-(%sp)          /* JIODone */
        rts

        .even
clean_room_identity:
        .ascii  "NewSheep clean-room ATA driver"
        .byte   0

        .even
install_count:
        .word   0

install_refnum:
        .word   kMasterRefNum

install_drive_base:
        .word   kMasterDriveNum

raw_io_enabled:
        .word   0

install_removable:
		.byte   0

        .even
install_snapshots:
        .space  14 * kMaxDrives         /* start/count/status/map-index records */

        .even
drive_records:
        .space  stSize * kMaxDrives

        .even
partition_buffer:
        .space  512

		.even
identify_buffer:
		.space  512
