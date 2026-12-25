# Stream's server as a systemd unit: a Mac's sign-in with aza, kept in memory.
{
  config,
  lib,
  ...
}:
let
  cfg = config.services.stream-server;
in
{
  options.services.stream-server = {
    enable = lib.mkEnableOption "Stream's server";
    package = lib.mkOption { type = lib.types.package; };
    port = lib.mkOption {
      type = lib.types.port;
      default = 3050;
    };
    slice = lib.mkOption {
      type = lib.types.str;
      default = "system.slice";
    };
  };

  config = lib.mkIf cfg.enable {
    systemd.services.stream-server = {
      description = "Stream server";
      after = [ "network-online.target" ];
      wants = [ "network-online.target" ];
      wantedBy = [ "multi-user.target" ];
      environment.STREAM_LISTEN = "127.0.0.1:${toString cfg.port}";
      serviceConfig = {
        # Told once the port is open; requests under way get 8 s at the end.
        Type = "notify";
        TimeoutStopSec = "12s";
        ExecStart = lib.getExe cfg.package;
        DynamicUser = true;
        ProtectSystem = "strict";
        ProtectHome = true;
        PrivateTmp = true;
        PrivateDevices = true;
        NoNewPrivileges = true;
        RestrictAddressFamilies = [
          "AF_UNIX"
          "AF_INET"
          "AF_INET6"
        ];
        CapabilityBoundingSet = "";
        SystemCallFilter = [ "@system-service" ];
        UMask = "0077";
        MemoryMax = "64M";
        Slice = cfg.slice;
        Restart = "always";
        RestartSec = "2s";
      };
    };
  };
}
