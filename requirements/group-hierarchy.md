Each group must have its own hierarchy of documents.

Think of it like a filesystem - where it has folders and documents inside the folders.

All users must have read or write access when assigned to a group. Depending
on which behavior, it can either only read or modify the folder hierarchy.

Document classes have a feature, that specifies that all documents are assigned
to a certain folder for a specified group during creation. This gets inherited.

So e.g. it must be possible to specify, that an invoice is uploaded to finance group
inside invoices and for a warehouse group inside a different folder for them at the same time.
