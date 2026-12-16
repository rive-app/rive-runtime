import 'dart:io';

import 'package:core_generator/src/configuration.dart';
import 'package:core_generator/src/definition.dart';
import 'package:core_generator/src/field_types/initialize.dart';

void main(List<String> arguments) async {
  initializeFields();
  // Listing order differs between filesystems, so sort for stable output.
  final paths = await Directory(defsPath)
      .list(recursive: true)
      .where((e) => e is File && e.path.toLowerCase().endsWith('.json'))
      .map((e) => e.path)
      .toList();
  paths.sort();
  for (final path in paths) {
    Definition.make(path.substring(defsPath.length).replaceAll('\\', '/'));
  }
  await Definition.generate();
}
