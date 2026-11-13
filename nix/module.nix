# The Stream node as a systemd unit, keeping everyone's files in /var/lib/stream-node.
{
  config,
  lib,
  ...
}:
let
  cfg = config.services.stream-node;
in
{
  options.services.stream-node = {
    enable = lib.mkEnableOption "the Stream node";
    package = lib.mkOption { type = lib.types.package; };
    port = lib.mkOption {
      type = lib.types.port;
      default = 3050;
    };
    environment = lib.mkOption {
      type = lib.types.attrsOf lib.types.str;
      default = { };
      description = "STREAM_QUOTA, STREAM_QUOTAS, STREAM_MAX_TOTAL and the rest.";
    };
    slice = lib.mkOption {
      type = lib.types.str;
      default = "system.slice";
    };
  };

  config = lib.mkIf cfg.enable {
    systemd.services.stream-node = {
      description = "Stream node";
      after = [ "network-online.target" ];
      wants = [ "network-online.target" ];
      wantedBy = [ "multi-user.target" ];
      environment = {
        STREAM_DATA = "/var/lib/stream-node";
        STREAM_PORT = toString cfg.port;
      }
      // cfg.environment;
      serviceConfig = {
        ExecStart = lib.getExe cfg.package;
        DynamicUser = true;
        StateDirectory = "stream-node";
        StateDirectoryMode = "0700";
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
        MemoryMax = "256M";
        Slice = cfg.slice;
        Restart = "always";
        RestartSec = "2s";
      };
    };
  };
}
