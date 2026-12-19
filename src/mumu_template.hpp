#pragma once

namespace hub::mumu_provision::detail {
// Android 12 NEMUX, reduced to clean hardware and the local ADB rule.
// IDs, device path and ports are substituted at creation, never imported from a VM.
inline constexpr char vm_xml[] = R"nemu(<?xml version="1.0"?>
<VirtualBox xmlns="http://www.virtualbox.org/" version="1.18-windows">
  <Machine uuid="{@VM@}" name="@NAME@" OSType="Linux26_64" snapshotFolder="Snapshots" lastStateChange="2000-01-01T00:00:00Z">
    <MediaRegistry>
      <HardDisks>
        <HardDisk uuid="{@SYSTEM@}" location="@SYSTEM_PATH@" format="VDI" type="Readonly"/>
        <HardDisk uuid="{@OTA@}" location="ota.vdi" format="VDI" type="Normal"/>
        <HardDisk uuid="{@DATA@}" location="data.vdi" format="VDI" type="Normal"/>
      </HardDisks>
    </MediaRegistry>
    <ExtraData>
      <ExtraDataItem name="VBoxInternal/Devices/VAddressDevice/0/Config/instance_name" value="@INSTANCE@"/>
      <ExtraDataItem name="VBoxInternal/Devices/VAddressDevice/0/Config/machine_name" value="@NAME@"/>
      <ExtraDataItem name="VBoxInternal/Devices/VAddressDevice/0/PCIDeviceNo" value="9"/>
      <ExtraDataItem name="VBoxInternal/Devices/VAddressDevice/0/PCIFunctionNo" value="0"/>
      <ExtraDataItem name="VBoxInternal/Devices/VAddressDevice/0/Trusted" value="1"/>
      <ExtraDataItem name="VBoxInternal/MemoryFreePFN" value="0"/>
      <ExtraDataItem name="VBoxInternal/MemoryShared" value="0"/>
      <ExtraDataItem name="VBoxInternal/PDM/Devices/VAddressDevice/Path" value="@DEVICE@"/>
    </ExtraData>
    <Hardware>
      <CPU count="4">
        <PAE enabled="true"/>
        <SpecCtrl enabled="true"/>
        <L1DFlushOn scheduling="false"/>
        <MDSClearOn scheduling="false"/>
        <LongMode enabled="true"/>
        <X2APIC enabled="true"/>
        <HardwareVirtExLargePages enabled="true"/>
      </CPU>
      <Memory RAMSize="5120"/>
      <HID Pointing="USBTablet"/>
      <Chipset type="ICH9"/>
      <Paravirt provider="KVM"/>
      <Boot>
        <Order position="1" device="HardDisk"/>
        <Order position="2" device="None"/>
        <Order position="3" device="None"/>
        <Order position="4" device="None"/>
      </Boot>
      <BIOS>
        <IOAPIC enabled="true"/>
        <Logo fadeIn="false" fadeOut="false" displayTime="0"/>
        <BootMenu mode="Disabled"/>
      </BIOS>
      <USB>
        <Controllers>
          <Controller name="OHCI" type="OHCI"/>
        </Controllers>
      </USB>
      <Network>
        <Adapter slot="0" enabled="true" MACAddress="@MAC@" type="virtio">
          <DisabledModes>
            <InternalNetwork name="intnet"/>
            <HostOnlyInterface name="VirtualBox Host-Only Ethernet Adapter"/>
            <NATNetwork name="NatNetwork"/>
          </DisabledModes>
          <NAT>
            <Alias proxy-only="true"/>
            <Forwarding name="ADB_PORT" proto="1" hostip="127.0.0.1" hostport="@PORT@" guestport="5555"/>
          </NAT>
        </Adapter>
      </Network>
      <AudioAdapter driver="DirectSound" enabled="true" enabledIn="true" enabledOut="true"/>
      <RTC localOrUTC="UTC"/>
      <Clipboard/>
      <StorageControllers>
        <StorageController name="VirtIO" type="VirtioSCSI" PortCount="3" useHostIOCache="true" Bootable="true">
          <AttachedDevice nonrotational="true" type="HardDisk" hotpluggable="false" port="0" device="0">
            <Image uuid="{@SYSTEM@}"/>
          </AttachedDevice>
          <AttachedDevice nonrotational="true" type="HardDisk" hotpluggable="false" port="1" device="0">
            <Image uuid="{@OTA@}"/>
          </AttachedDevice>
          <AttachedDevice nonrotational="true" discard="true" type="HardDisk" hotpluggable="false" port="2" device="0">
            <Image uuid="{@DATA@}"/>
          </AttachedDevice>
        </StorageController>
      </StorageControllers>
    </Hardware>
  </Machine>
</VirtualBox>
)nemu";
}
