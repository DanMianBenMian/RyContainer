import SwiftUI
import UIKit

/// "File" menu — a native host file browser over Documents/GuestData.
///
/// This is NOT a guest process and does not run inside the microkernel: it is
/// ordinary SwiftUI/FileManager code so it stays responsive even while the
/// interpreter is executing kernel instructions.
struct FileMenuView: View {
    @ObservedObject private var data = GuestData.shared
    @State private var path: [URL] = []
    @State private var items: [FileItem] = []
    @State private var showNewFolder = false
    @State private var folderName = ""
    @State private var shareURL: URL?

    private var currentDir: URL { path.last ?? data.root }

    var body: some View {
        NavigationStack {
            List {
                if !path.isEmpty {
                    Button {
                        _ = path.popLast()
                        refresh()
                    } label: {
                        Label(".. 返回上一级", systemImage: "chevron.left")
                            .foregroundColor(Theme.accent)
                            .font(.system(size: 13, weight: .medium))
                    }
                }
                if items.isEmpty {
                    Text("空文件夹")
                        .font(.system(size: 12))
                        .foregroundColor(Theme.textFaint)
                        .frame(maxWidth: .infinity, alignment: .center)
                        .padding(.vertical, 24)
                } else {
                    ForEach(items) { item in
                        HStack(spacing: 10) {
                            Image(systemName: item.isDirectory ? "folder.fill" : "doc.text")
                                .font(.system(size: 18))
                                .foregroundColor(item.isDirectory ? Theme.iconName : Theme.iconInfo)
                            VStack(alignment: .leading, spacing: 2) {
                                Text(item.name)
                                    .font(.system(size: 13))
                                    .lineLimit(1)
                                Text(item.isDirectory ? "文件夹" : formatBytes(item.size))
                                    .font(.system(size: 10))
                                    .foregroundColor(Theme.textFaint)
                            }
                            Spacer()
                            if !item.isDirectory {
                                Button {
                                    shareURL = item.url
                                } label: {
                                    Image(systemName: "square.and.arrow.up")
                                        .font(.system(size: 14))
                                        .foregroundColor(Theme.accent)
                                }
                                .buttonStyle(.plain)
                            }
                        }
                        .contentShape(Rectangle())
                        .onTapGesture {
                            if item.isDirectory {
                                path.append(item.url)
                                refresh()
                            } else {
                                shareURL = item.url
                            }
                        }
                        .swipeActions(edge: .trailing, allowsFullSwipe: false) {
                            Button(role: .destructive) {
                                if data.delete(item) { refresh() }
                            } label: {
                                Label("删除", systemImage: "trash")
                            }
                        }
                    }
                }
            }
            .navigationTitle(path.last?.lastPathComponent ?? "GuestData")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .topBarTrailing) {
                    Button {
                        folderName = ""
                        showNewFolder = true
                    } label: {
                        Image(systemName: "folder.badge.plus")
                    }
                }
            }
            .onAppear(perform: refresh)
        }
        .alert("新建文件夹", isPresented: $showNewFolder) {
            TextField("名称", text: $folderName)
            Button("取消", role: .cancel) {}
            Button("创建") {
                if data.makeFolder(in: currentDir, named: folderName) { refresh() }
            }
        }
        .sheet(isPresented: Binding(get: { shareURL != nil },
                                    set: { if !$0 { shareURL = nil } })) {
            if let url = shareURL { ShareSheet(items: [url]) }
        }
    }

    private func refresh() {
        items = data.list(currentDir)
    }

    private func formatBytes(_ n: Int64) -> String {
        if n < 1024 { return "\(n) B" }
        if n < 1024 * 1024 { return String(format: "%.1f KB", Double(n) / 1024) }
        return String(format: "%.1f MB", Double(n) / 1024 / 1024)
    }
}

private struct ShareSheet: UIViewControllerRepresentable {
    let items: [Any]
    func makeUIViewController(context: Context) -> UIActivityViewController {
        UIActivityViewController(activityItems: items, applicationActivities: nil)
    }
    func updateUIViewController(_ vc: UIActivityViewController, context: Context) {}
}
