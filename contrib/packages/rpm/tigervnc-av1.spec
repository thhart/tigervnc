Name:           tigervnc-av1
Version:        1.16.80
Release:        1%{?dist}
Summary:        TigerVNC with AV1 encoding — drop-in replacement for tigervnc
License:        GPLv2+
URL:            https://github.com/thhart/tigervnc
# Replaces x0vncserver binary from tigervnc but coexists with Xvnc

# No source — built from pre-compiled binaries
AutoReqProv:    no

%description
Drop-in replacement for TigerVNC with royalty-free AV1 video encoding
via SVT-AV1. Replaces /usr/bin/x0vncserver with AV1-capable version.
Backward compatible — legacy clients still get Tight/ZRLE encoding.
AV1 clients (VncExplorer) get encoding #51 with inter-frame compression.

%install
mkdir -p %{buildroot}/usr/bin
mkdir -p %{buildroot}/usr/local/lib64
mkdir -p %{buildroot}/etc/systemd/system

# Replace system x0vncserver
cp /root/tigervnc-av1/build-av1/unix/x0vncserver/x0vncserver %{buildroot}/usr/bin/x0vncserver

# SVT-AV1 shared library
cp /usr/local/lib64/libSvtAv1Enc.so* %{buildroot}/usr/local/lib64/

# systemd service
cat > %{buildroot}/etc/systemd/system/x0vncserver-av1.service << 'EOF'
[Unit]
Description=TigerVNC AV1 x0vncserver on display :1
After=network.target

[Service]
Type=simple
Environment=LD_LIBRARY_PATH=/usr/local/lib64:/usr/local/lib
Environment=DISPLAY=:1
Environment=XAUTHORITY=/root/.Xauthority
ExecStart=/usr/bin/x0vncserver -rfbport 5901 -rfbauth /root/.vnc/passwd -SecurityTypes VncAuth -FrameRate 30 -PollingCycle 16 -MaxProcessorUsage 95
Restart=on-failure
RestartSec=5

[Install]
WantedBy=multi-user.target
EOF

%files
/usr/bin/x0vncserver
/usr/local/lib64/libSvtAv1Enc.so
/usr/local/lib64/libSvtAv1Enc.so.2
/usr/local/lib64/libSvtAv1Enc.so.2.3.0
/etc/systemd/system/x0vncserver-av1.service

%post
ldconfig
systemctl daemon-reload
echo ""
echo "TigerVNC AV1 installed. x0vncserver now supports AV1 encoding #51."
echo "  systemctl start x0vncserver-av1    # start on port 5901"
echo "  systemctl enable x0vncserver-av1   # enable on boot"
echo ""

%postun
ldconfig
systemctl daemon-reload
