import Foundation
import Security

/// Grants and session keys, kept in the Keychain (this device only).
nonisolated struct StreamKeychain: Sendable {
    let service: String

    private func query(_ key: String) -> [String: Any] {
        [
            kSecClass as String: kSecClassGenericPassword,
            kSecAttrService as String: service,
            kSecAttrAccount as String: key,
        ]
    }

    func get(_ key: String) -> String? {
        var q = query(key)
        q[kSecReturnData as String] = true
        q[kSecMatchLimit as String] = kSecMatchLimitOne
        var out: CFTypeRef?
        guard SecItemCopyMatching(q as CFDictionary, &out) == errSecSuccess, let data = out as? Data else { return nil }
        return String(data: data, encoding: .utf8)
    }

    func set(_ key: String, _ value: String?) {
        var q = query(key)
        guard let value else {
            SecItemDelete(q as CFDictionary)
            return
        }
        // Keep the item's access list intact when refreshing a grant.
        let data = Data(value.utf8)
        let changes = [kSecValueData as String: data]
        guard SecItemUpdate(q as CFDictionary, changes as CFDictionary) == errSecItemNotFound else { return }
        q[kSecValueData as String] = data
        q[kSecAttrAccessible as String] = kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly
        SecItemAdd(q as CFDictionary, nil)
    }
}
