# OrzAudioCore ABI report

- ABI: 1.1
- Platform: darwin-arm64 (64-bit)
- Public symbols: 17

| Struct | Size | Align | Fields |
|---|---:|---:|---|
| `orz_decoder_config` | 56 | 8 | struct_size@0, abi_version@4, subsong@8, reserved_flags@12, max_input_bytes@16, reserved@24 |
| `orz_stream_info` | 72 | 8 | struct_size@0, abi_version@4, sample_rate@8, channels@12, duration_seconds@16, subsong_count@24, capabilities@28, reserved@32, format_id@64 |
| `orz_format_info` | 80 | 8 | struct_size@0, abi_version@4, format_id@8, display_name@16, decoder_id@24, decoder_version@32, category@40, capabilities@48, platform_flags@52, reserved@56, group@72 |
| `orz_subsong_info` | 64 | 8 | struct_size@0, abi_version@4, index@8, flags@12, duration_seconds@16, title@24, reserved@32 |
| `orz_decoder_stats` | 96 | 8 | struct_size@0, abi_version@4, render_calls@8, rendered_frames@16, seek_calls@24, seek_fast_forward_calls@32, subsong_selects@40, end_of_stream_count@48, input_bytes@56, reserved@64 |
| `orz_probe_result` | 40 | 8 | struct_size@0, abi_version@4, format_id@8, confidence@16, reserved_flags@20, reserved@24 |

## Exported symbols

```
orz_abi_version
orz_build_info
orz_decoder_cancel
orz_decoder_create_file_v1
orz_decoder_create_memory
orz_decoder_destroy_v1
orz_decoder_get_stats
orz_decoder_get_stream_info
orz_decoder_render_f32
orz_decoder_reset
orz_decoder_seek
orz_decoder_select_subsong_v1
orz_get_format_count
orz_get_format_info
orz_get_subsong_info
orz_probe
orz_status_message
```

