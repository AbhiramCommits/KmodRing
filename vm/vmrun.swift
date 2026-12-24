// Boot a Linux kernel and an initramfs with Apple's Virtualization framework (Apple silicon).
// Usage: vmrun KERNEL INITRD CPUS MEMORY_MB TIMEOUT_S ["kernel arguments"]
import Foundation
import Virtualization

let a = CommandLine.arguments
guard a.count >= 6 else { fatalError("usage: vmrun KERNEL INITRD CPUS MEMORY_MB TIMEOUT_S [ARGS]") }
let boot = VZLinuxBootLoader(kernelURL: URL(fileURLWithPath: a[1]))
boot.initialRamdiskURL = URL(fileURLWithPath: a[2])
boot.commandLine = "console=hvc0 panic=-1 loglevel=7 kunit.enable=1 log_buf_len=64M " + (a.count > 6 ? a[6] : "")
let config = VZVirtualMachineConfiguration()
config.bootLoader = boot
config.cpuCount = Int(a[3])!
config.memorySize = UInt64(a[4])! << 20
let console = VZVirtioConsoleDeviceSerialPortConfiguration()
console.attachment = VZFileHandleSerialPortAttachment(
    fileHandleForReading: nil, fileHandleForWriting: FileHandle.standardOutput)
config.serialPorts = [console]
config.entropyDevices = [VZVirtioEntropyDeviceConfiguration()]
try config.validate()

final class Delegate: NSObject, VZVirtualMachineDelegate {
    func guestDidStop(_ vm: VZVirtualMachine) { exit(0) }
    func virtualMachine(_ vm: VZVirtualMachine, didStopWithError error: Error) {
        FileHandle.standardError.write("vmrun: \(error)\n".data(using: .utf8)!)
        exit(1)
    }
}
let delegate = Delegate()
let vm = VZVirtualMachine(configuration: config)
vm.delegate = delegate
vm.start { result in
    if case .failure(let error) = result {
        FileHandle.standardError.write("vmrun: \(error)\n".data(using: .utf8)!)
        exit(1)
    }
}
DispatchQueue.main.asyncAfter(deadline: .now() + Double(a[5])!) {
    FileHandle.standardError.write("vmrun: timeout\n".data(using: .utf8)!)
    exit(2)
}
RunLoop.main.run()
